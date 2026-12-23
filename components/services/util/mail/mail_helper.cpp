#include "mail_helper.h"

#include <algorithm>
#include <iterator>
#include <list>
#include <sstream>
#include <stdexcept>
#include <tuple>

// mailio includes
#include <mailio/message.hpp>

#include "smtp_session.h"
#include "util/types.h"

#include "util/secrets/secrets_helper.h"
#include "util/secrets/secret_keys.h"

#include "sql_util/database_access/transaction.h"

namespace Mail {
   
MailMessage::MailMessage(const MailAddress& from, const MailAddressList& to)
    : from_(from), to_(to) {
}

MailMessage::MailMessage(const MailAddress& from, const MailAddress& to)
    : from_(from), to_{ to } {
}

void MailMessage::AddAttachment(const std::string& filename,
                                const std::string& content,
                                const std::string& contentType) {
    attachments_.push_back({filename, content, contentType});
}

namespace {

constexpr std::size_t kMaxHeaderValueLength = 900;
// RFC 5322 2.1.1: the most characters in a line, not counting its CRLF.
constexpr std::size_t kMaxHeaderLineLength = 998;

// A header mailio writes, or one that says who the message is from or to.
bool IsOwnHeader(std::string_view nameLower) {
    constexpr std::string_view kOwn[] = {
        "from", "sender", "reply-to", "to", "cc", "bcc", "subject", "date",
        "message-id", "mime-version"};
    return std::find(std::begin(kOwn), std::end(kOwn), nameLower) != std::end(kOwn) ||
        nameLower.starts_with("content-");
}

}  // namespace

void MailMessage::AddHeader(std::string_view name, std::string_view value) {
    // The messages never quote what was refused: it may hold line breaks, and
    // these end up in the log.
    const auto refuse = [](const char* why) {
        throw std::invalid_argument(std::string("MailMessage::AddHeader - ") + why);
    };
    if (name.empty()) refuse("the name is empty.");
    for (char c : name) {
        // Printable ASCII is ' ' to '~'; a name can't have the space either.
        if (c <= ' ' || c > '~' || c == ':') {
            refuse("a name is printable ASCII, with no space or colon.");
        }
    }
    if (value.find_first_not_of(' ') == std::string_view::npos) refuse("the value is empty.");
    if (value.size() > kMaxHeaderValueLength) refuse("the value is over 900 characters.");
    for (char c : value) {
        if (c < ' ' || c > '~') refuse("a value is printable ASCII, with no line break.");
    }
    if (name.size() + 2 + value.size() > kMaxHeaderLineLength) {
        refuse("the name and value are over 998 characters.");
    }
    const std::string nameLower = StringToLower(name);
    if (IsOwnHeader(nameLower)) refuse("the mail helper writes that header itself.");
    for (const auto& header : headers_) {
        if (StringToLower(header.first) == nameLower) refuse("that header was already added.");
    }
    headers_.emplace_back(name, value);
}

std::string MailMessageText(const MailMessage& message) {
    mailio::message msg;

    // Set From
    msg.from(mailio::mail_address(message.GetFrom().name, message.GetFrom().address));

    // Set To
    for (const auto& to : message.GetTo()) {
        msg.add_recipient(mailio::mail_address(to.name, to.address));
    }

    // Set Subject
    msg.subject(message.GetSubject());

    // Set Body (prefer HTML if set, otherwise text)
    if (!message.GetBodyHtml().empty()) {
        msg.content_type(mailio::message::media_type_t::TEXT, "html", "utf-8");
        msg.content(message.GetBodyHtml());
    }
    else {
        msg.content_type(mailio::message::media_type_t::TEXT, "plain", "utf-8");
        msg.content(message.GetBodyText());
    }

    // Add attachments
    const auto& attachments = message.GetAttachments();
    if (!attachments.empty()) {
        std::list<std::tuple<std::istream&, mailio::string_t, mailio::message::content_type_t>> attList;
        std::vector<std::istringstream> streams;
        streams.reserve(attachments.size());

        for (const auto& att : attachments) {
            streams.emplace_back(att.content);
            mailio::message::content_type_t ct(
                mailio::message::media_type_t::TEXT, att.contentType.empty() ? "calendar" : att.contentType);
            attList.emplace_back(streams.back(), att.filename, ct);
        }
        msg.attach(attList);
    }

    // The app's own headers go first, written here and not by mailio, which
    // breaks a value at 78 characters, inside an address if need be. The order
    // of headers means nothing, and in front of mailio's text they can't
    // disturb a byte of it.
    std::string text;
    for (const auto& [name, value] : message.GetHeaders()) {
        if (name.front() == '.') {
            text += '.';
        }
        text += name + ": " + value + "\r\n";
    }
    std::string mailioText;
    msg.format(mailioText, {/*dot_escape*/true});
    return text + mailioText;
}

namespace {

class MailHelperImpl : public MailHelper {
public:
    MailHelperImpl() = delete;
    MailHelperImpl(
        const std::string_view server,
        unsigned int port,
        const std::string_view smtpUsername,
        const std::string_view password,
        MailAuthMethod authMethod,
        std::chrono::milliseconds timeout);
    MailHelperImpl(const MailHelperImpl&) = default;
    MailHelperImpl& operator=(const MailHelperImpl&) = default;
    ~MailHelperImpl() override = default;

    void SendMail(const MailMessage& message) override;

    std::string SmtpUsernameFor(const MailAddress& from) const override {
        return ResolveSmtpUsername(smtpUsername_, from.address);
    }

private:
    std::string server_;
    unsigned int port_ = 0;
    std::string smtpUsername_;
    std::string password_;
    MailAuthMethod authMethod_;
    std::chrono::milliseconds timeout_;
};

MailHelperImpl::MailHelperImpl(
    const std::string_view server,
    unsigned int port,
    const std::string_view smtpUsername,
    const std::string_view password,
    MailAuthMethod authMethod,
    std::chrono::milliseconds timeout)
    : server_(server), port_(port), smtpUsername_(smtpUsername),
      password_(password), authMethod_(authMethod), timeout_(timeout) {
}

SmtpSecurity ConvertAuthMethod(MailAuthMethod method) {
    switch (method) {
        case MailAuthMethod::MAIL_AUTH_METHOD_LOGIN:
            return SmtpSecurity::Tls;
        case MailAuthMethod::MAIL_AUTH_METHOD_TLS:
            return SmtpSecurity::StartTls;
        default:
            throw std::invalid_argument("ConvertAuthMethod - Unsupported MailAuthMethod.");
    }
}

void MailHelperImpl::SendMail(const MailMessage& message) {
    // Everything that can be wrong with the message or the settings comes out
    // here, before a connection is opened.
    const SmtpSecurity security = ConvertAuthMethod(authMethod_);
    const std::string text = MailMessageText(message);
    std::vector<std::string> recipients;
    for (const MailAddress& to : message.GetTo()) {
        recipients.push_back(to.address);
    }

    SmtpSession session(
        SmtpServer{server_, port_, security, SmtpUsernameFor(message.GetFrom()), password_},
        timeout_);
    session.Deliver(message.GetFrom().address, recipients, text);
}

}  // namespace {

MailAuthMethod ParseMailAuthMethod(const std::string_view methodStr) {
    if (methodStr == "login") {
        return MailAuthMethod::MAIL_AUTH_METHOD_LOGIN;
    }
    else if (methodStr == "tls") {
        return MailAuthMethod::MAIL_AUTH_METHOD_TLS;
    }
    else {
        throw std::invalid_argument("ParseMailAuthMethod - Unsupported MailAuthMethod string.");
     }
}

std::string ResolveSmtpUsername(
    std::string_view configuredUsername, std::string_view fromAddress) {
    return configuredUsername.empty()
        ? std::string(fromAddress)
        : std::string(configuredUsername);
}

MailHelperPtr MakeMailHelper(
    const std::string_view server,
    unsigned int port,
    const std::string_view password,
    MailAuthMethod authMethod) {
    return MakeMailHelper(server, port, /*smtpUsername=*/"", password, authMethod);
}

MailHelperPtr MakeMailHelper(
    const std::string_view server,
    unsigned int port,
    const std::string_view smtpUsername,
    const std::string_view password,
    MailAuthMethod authMethod,
    std::chrono::milliseconds timeout) {
    return std::make_shared<MailHelperImpl>(
        server, port, smtpUsername, password, authMethod, timeout);
}

MailHelperPtr MakeMailHelper(Transaction& transaction, Secrets::SecretsHelperPtr secretsHelper) {
    std::string server = secretsHelper->LookupSecret(transaction, Secrets::kMailServerName);
    std::string portStr = secretsHelper->LookupSecret(transaction, Secrets::kMailServerPort);
    unsigned int port = static_cast<unsigned int>(std::stoul(portStr));
    std::string smtpUsername =
        secretsHelper->LookupSecret(transaction, Secrets::kMailSmtpUsername);
    std::string password = secretsHelper->LookupSecret(transaction, Secrets::kMailAppPassword);
    // Phase 9.2: the framework ships an EMPTY default for mail_app_password so
    // no live credential sits in this public repo. Fail here, with a message an
    // operator can act on, rather than handing an empty password to the SMTP
    // server — mailio would surface that as an opaque authentication failure at
    // send time, far from the actual cause.
    if (password.empty()) {
        throw std::runtime_error(
            "config_secrets.mail_app_password is empty - cannot send mail. The "
            "framework ships no default for it (util/secrets/secret_values.cpp). "
            "Seed it from the HONUWARE_MAIL_APP_PASSWORD environment variable, "
            "which the application's database_helper reads at seed time "
            "(--recreate_database), or set the value through the secrets admin.");
    }
    std::string methodStr = secretsHelper->LookupSecret(transaction, Secrets::kMailServerMethod);
    MailAuthMethod authMethod = ParseMailAuthMethod(methodStr);
    return MakeMailHelper(server, port, smtpUsername, password, authMethod);
}

}  // namespace Mail


