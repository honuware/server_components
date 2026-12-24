#pragma once

#include <chrono>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "util/types.h"

namespace Secrets {

    class SecretsHelper;
    using SecretsHelperPtr = std::shared_ptr<SecretsHelper>;

}  // namespace Secrets {

class Transaction;

namespace Mail {

struct MailAddress {
    std::string name;
    std::string address;
};

using MailAddressList = std::vector<MailAddress>;

struct MailAttachment {
    std::string filename;     // e.g. "booking.ics"
    std::string content;      // Raw file content
    std::string contentType;  // e.g. "text/calendar"
};

// Name and value, in the order they were added.
using MailHeaderList = std::vector<std::pair<std::string, std::string>>;

class MailMessage {
public:
    MailMessage() = delete;
    MailMessage(const MailAddress& from, const MailAddressList& to);
    MailMessage(const MailAddress& from, const MailAddress& to);
    MailMessage(const MailMessage&) = default;
    MailMessage& operator=(const MailMessage&) = default;
    ~MailMessage() = default;

    // A subject is one line of plain text: any CR or LF is removed, whatever a
    // value put into it held, so it can't start another header. It is not HTML,
    // so nothing in it is escaped.
    void SetSubject(const std::string_view subject) { subject_ = RemoveCrLf(subject); }
    void SetBodyText(const std::string_view bodyText) { bodyText_ = bodyText; }
    void SetBodyHtml(const std::string_view bodyHtml) { bodyHtml_ = bodyHtml; }
    void AddAttachment(const std::string& filename, const std::string& content,
                       const std::string& contentType);
    // This message, whole, addressed to `to` instead.
    MailMessage WithRecipients(MailAddressList to) const;

    // Adds a header of the app's own, such as List-Unsubscribe. It goes out on
    // one line, whole, whatever its length.
    //
    // Throws std::invalid_argument, and adds nothing, for: an empty name or
    // value; a control character (a line break above all) or anything outside
    // printable ASCII in either; a name with a colon or a space; a value over
    // 900 characters, or a line over the 998 a mail server must take; a name
    // already added; and a name this helper writes itself (From, Sender,
    // Reply-To, To, Cc, Bcc, Subject, Date, Message-ID, MIME-Version and
    // Content-anything). Letter case makes no difference to a name. So no value
    // can add a second header, a recipient or body text.
    void AddHeader(std::string_view name, std::string_view value);

    const MailAddress& GetFrom() const { return from_; }
    const MailAddressList& GetTo() const { return to_; }
    const std::string& GetSubject() const { return subject_; }
    const std::string& GetBodyText() const { return bodyText_; }
    const std::string& GetBodyHtml() const { return bodyHtml_; }
    const std::vector<MailAttachment>& GetAttachments() const { return attachments_; }
    const MailHeaderList& GetHeaders() const { return headers_; }

private:
    MailAddress from_;
    MailAddressList to_;
    std::string subject_;
    std::string bodyText_;
    std::string bodyHtml_;
    std::vector<MailAttachment> attachments_;
    MailHeaderList headers_;
};

// The message as it goes to the mail server after DATA: headers, a blank line
// and the body, each line ending in CRLF, with a leading dot doubled as SMTP
// asks. The dot that ends the message isn't in it. Throws what mailio throws
// for a message it can't write. For a test of what is really sent, or that
// mailio refuses: TestMailHelper only stores messages.
std::string MailMessageText(const MailMessage& message);

// Connecting to the mail server or signing in failed, so no part of the message
// was handed over and it is safe to send again. Any other exception from
// SendMail may mean the server has the message: sending again could send it
// twice.
class MailNotSentError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// A second base of what SendMail throws when it signed in and then failed before
// the server was given any of the message: the server refused the sender, a
// recipient or the message unseen, or the connection was lost by then. So the
// failure can't depend on what the message says. The exception is otherwise what
// it would have been. This isn't a std::exception itself, or catching one
// wouldn't work. Not a reason to send again: a refusal would be repeated.
class FailedBeforeMessage {
public:
    virtual ~FailedBeforeMessage() = default;
};

class MailHelper {
public:
    virtual ~MailHelper() = default;

    // Throws MailNotSentError when connecting or signing in failed (above), and
    // some other std::exception for every other failure, which is a
    // FailedBeforeMessage too when the server had seen none of the message.
    virtual void SendMail(const MailMessage& message) = 0;

    // The username this helper would present to SMTP AUTH for a message from
    // `from`. Exposed so the wiring from config_secrets to the transport can be
    // asserted without a live server; the base answer is the historical one
    // (the sender address), which is what a test double also reports.
    virtual std::string SmtpUsernameFor(const MailAddress& from) const {
        return from.address;
    }

protected:
    MailHelper() = default;
    MailHelper(const MailHelper&) = default;
    MailHelper& operator=(const MailHelper&) = default;
};

using MailHelperPtr = std::shared_ptr<MailHelper>;

// True for an address no mail can reach: any whose domain ends in `.invalid`,
// the name RFC 2606 reserves for that. Accounts that were merged away and people
// without a sign-in have one.
bool IsUndeliverableAddress(std::string_view address);

// `inner`, except that recipients IsUndeliverableAddress names are left out, and
// a message with no other recipient isn't sent at all. Every helper
// MakeMailHelper makes is one of these. A null `inner` gives null.
MailHelperPtr WithoutUndeliverableRecipients(MailHelperPtr inner);

// A fixed underlying type, so a value outside the list (MakeMailHelper refuses
// one, and its test passes -1) is a defined value rather than undefined
// behaviour (UBSan, plan 6b.5).
enum MailAuthMethod : int {
    MAIL_AUTH_METHOD_LOGIN,
    MAIL_AUTH_METHOD_TLS
};

MailAuthMethod ParseMailAuthMethod(const std::string_view methodStr);

// Which name to log in with. Gmail authenticates the mailbox, so the sender
// address IS the username and `mail_smtp_username` stays empty; Amazon SES
// issues an IAM-derived AKIA... username that is nothing like an address, so
// there the configured value wins. An empty configured value therefore means
// "the way it always worked", and an existing database without the row keeps
// behaving exactly as before.
std::string ResolveSmtpUsername(
    std::string_view configuredUsername, std::string_view fromAddress);

MailHelperPtr MakeMailHelper(
    const std::string_view server,
    unsigned int port,
    const std::string_view password,
    MailAuthMethod authMethod);

// How long a mail server may keep SendMail waiting: this long for connecting
// and signing in together, then this long for each answer after that.
inline constexpr std::chrono::milliseconds kDefaultMailTimeout = std::chrono::seconds(60);

// As above, with an explicit SMTP AUTH username; empty falls back to the
// sender address (ResolveSmtpUsername).
MailHelperPtr MakeMailHelper(
    const std::string_view server,
    unsigned int port,
    const std::string_view smtpUsername,
    const std::string_view password,
    MailAuthMethod authMethod,
    std::chrono::milliseconds timeout = kDefaultMailTimeout);

MailHelperPtr MakeMailHelper(Transaction& transaction, Secrets::SecretsHelperPtr secretsHelper);

} // namespace Mail