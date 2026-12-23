#include "mail_helper.h"

#include <algorithm>
#include <iterator>
#include <list>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

// mailio includes
#include <mailio/message.hpp>

#include "smtp_session.h"

#include <openssl/evp.h>

#include "util/logging.h"
#include "util/secrets/secrets_helper.h"
#include "util/secrets/secret_keys.h"
#include "util/types.h"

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

MailMessage MailMessage::WithRecipients(MailAddressList to) const {
    MailMessage message(*this);
    message.to_ = std::move(to);
    return message;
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

// The name on one line: each run of line breaks and NULs in it becomes one
// space, so that it can't start another header.
std::string OneLineName(std::string_view name) {
    std::string line;
    line.reserve(name.size());
    bool inBreak = false;
    for (char c : name) {
        const bool isBreak = c == '\r' || c == '\n' || c == '\0';
        if (!isBreak) {
            line += c;
        }
        else if (!inBreak) {
            line += ' ';
        }
        inBreak = isBreak;
    }
    return line;
}

// Whether mailio takes the name as it is: it throws "Name format error." for
// anything but tabs and printable ASCII, and for a quote or a backslash.
bool IsPlainName(std::string_view name) {
    return std::all_of(name.begin(), name.end(), [](char c) {
        return c == '\t' || (c >= ' ' && c <= '~' && c != '"' && c != '\\');
    });
}

std::string Base64Encode(std::string_view text) {
    // Four characters for every three bytes, and the NUL OpenSSL ends with.
    std::string encoded((text.size() + 2) / 3 * 4 + 1, '\0');
    const int length = EVP_EncodeBlock(
        reinterpret_cast<unsigned char*>(encoded.data()),
        reinterpret_cast<const unsigned char*>(text.data()),
        static_cast<int>(text.size()));
    encoded.resize(static_cast<size_t>(length));
    return encoded;
}

// The name as RFC 2047 encoded words, each on a line of its own, to go before an
// address of `addressSize` characters. mailio can encode a name too, but it cuts
// a long one after a number of bytes, which can be inside a character; the RFC
// wants whole characters in each word.
std::string EncodedWords(std::string_view name, size_t addressSize) {
    // 42 bytes are 56 characters of base64 and make a word of 68, which with
    // "From: " before it stays within the RFC's 76 characters to a line.
    constexpr size_t kMaxBytesInWord = 42;
    constexpr size_t kMaxBytesInCharacter = 4;
    constexpr size_t kMaxLine = 76;
    std::string words;
    size_t lastWordSize = 0;
    while (!name.empty()) {
        size_t length = (std::min)(name.size(), kMaxBytesInWord);
        // Back to the start of a character, if this would cut one. Bytes that
        // aren't UTF-8 may have no start nearby, and are cut where they are.
        while (length < name.size() && length > kMaxBytesInWord - kMaxBytesInCharacter &&
               (static_cast<unsigned char>(name[length]) & 0xC0) == 0x80) {
            --length;
        }
        if (!words.empty()) {
            words += " \r\n";  // mailio folds the header here.
        }
        const std::string word =
            "=?UTF-8?B?" + Base64Encode(name.substr(0, length)) + "?=";
        words += word;
        lastWordSize = word.size();
        name.remove_prefix(length);
    }
    // mailio puts the address after the last word, however long that makes the
    // line. The most there can be on it: "From: ", the word, a space, the address
    // in its brackets, and the comma before the next recipient.
    if (std::string_view("From: ").size() + lastWordSize + 1 + addressSize + 2 + 1 >
        kMaxLine) {
        words += " \r\n ";  // A last line of only a space, for the address.
    }
    return words;
}

// Whether the address holds only the ASCII characters mailio takes in one, and any
// that aren't ASCII. mailio skips its own check when one isn't, and writes the
// address into the headers and the SMTP commands as it is: a line break or a ">"
// in it could start another header, or name another recipient.
bool IsSafeAddress(std::string_view address) {
    constexpr std::string_view kSigns = "!#$%&'*+-.@/=?^_`{|}~";
    return std::all_of(address.begin(), address.end(), [&](char c) {
        return static_cast<unsigned char>(c) >= 0x80 || (c >= 'a' && c <= 'z') ||
               (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               kSigns.find(c) != std::string_view::npos;
    });
}

// The address with its name as a mail program needs it to show what was typed.
mailio::mail_address ToMailioAddress(const MailAddress& address) {
    if (!IsSafeAddress(address.address)) {
        throw std::invalid_argument("Address format error.");  // mailio's own words.
    }
    const std::string name = OneLineName(address.name);
    if (IsPlainName(name)) {
        return mailio::mail_address(name, address.address);
    }
    // mailio writes a name marked UTF8 as it is given, without quotes around
    // it: in quotes, encoded words would be shown undecoded.
    return mailio::mail_address(
        mailio::string_t(EncodedWords(name, address.address.size()), "UTF-8",
                         mailio::codec::codec_t::UTF8),
        address.address);
}

// The message as mailio takes it, ready to send or to format as text.
mailio::message MakeMailioMessage(const MailMessage& message) {
    mailio::message msg;

    // Set From
    msg.from(ToMailioAddress(message.GetFrom()));

    // Set To
    for (const auto& to : message.GetTo()) {
        msg.add_recipient(ToMailioAddress(to));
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

    return msg;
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

class DeliverableMailHelper : public MailHelper {
public:
    explicit DeliverableMailHelper(MailHelperPtr inner) : inner_(std::move(inner)) {}

    void SendMail(const MailMessage& message) override {
        MailAddressList deliverable;
        for (const MailAddress& to : message.GetTo()) {
            if (IsUndeliverableAddress(to.address)) {
                // The address stays out of the log.
                LogInfo() << "[mail] event=undeliverable_recipient_dropped\n";
            } else {
                deliverable.push_back(to);
            }
        }
        if (deliverable.size() == message.GetTo().size()) {
            inner_->SendMail(message);
        } else if (!deliverable.empty()) {
            inner_->SendMail(message.WithRecipients(std::move(deliverable)));
        }
    }

    std::string SmtpUsernameFor(const MailAddress& from) const override {
        return inner_->SmtpUsernameFor(from);
    }

private:
    MailHelperPtr inner_;
};

}  // namespace {

std::string MailMessageText(const MailMessage& message) {
    const mailio::message msg = MakeMailioMessage(message);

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

bool IsUndeliverableAddress(std::string_view address) {
    std::string domain = StringToLower(StringTrim(address));
    const size_t at = domain.rfind('@');
    if (at == std::string::npos) {
        return false;
    }
    domain.erase(0, at + 1);
    // A trailing dot names the same domain.
    while (!domain.empty() && domain.back() == '.') {
        domain.pop_back();
    }
    // The dot in front makes "invalid" itself match, and "notinvalid" not.
    return ("." + domain).ends_with(".invalid");
}

MailHelperPtr WithoutUndeliverableRecipients(MailHelperPtr inner) {
    if (!inner) {
        return nullptr;
    }
    return std::make_shared<DeliverableMailHelper>(std::move(inner));
}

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
    return WithoutUndeliverableRecipients(std::make_shared<MailHelperImpl>(
        server, port, smtpUsername, password, authMethod, timeout));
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


