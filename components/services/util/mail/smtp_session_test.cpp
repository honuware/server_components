#include "smtp_session.h"

#include <atomic>
#include <chrono>
#include <exception>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <mailio/message.hpp>
#include <mailio/smtp.hpp>
#include <openssl/evp.h>
#include <openssl/x509.h>

#include "mail_helper.h"

// Sending, against a mail server of the test's own on the loopback address. No
// test here reaches the internet.

namespace Mail {
namespace {

using boost::asio::ip::tcp;
using testing::HasSubstr;
using testing::Not;
using namespace std::chrono_literals;

// A TLS context with a self-signed certificate made on the spot, so no private
// key sits in this public repository.
boost::asio::ssl::context MakeServerTls() {
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(
        EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "P-256"), &EVP_PKEY_free);
    std::unique_ptr<X509, decltype(&X509_free)> certificate(X509_new(), &X509_free);
    ASN1_INTEGER_set(X509_get_serialNumber(certificate.get()), 1);
    X509_gmtime_adj(X509_getm_notBefore(certificate.get()), -3600);
    X509_gmtime_adj(X509_getm_notAfter(certificate.get()), 3600);
    X509_set_pubkey(certificate.get(), key.get());
    X509_NAME* name = X509_get_subject_name(certificate.get());
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
        reinterpret_cast<const unsigned char*>("localhost"), -1, -1, 0);
    X509_set_issuer_name(certificate.get(), name);
    X509_sign(certificate.get(), key.get(), EVP_sha256());

    boost::asio::ssl::context context(boost::asio::ssl::context::tls_server);
    SSL_CTX_use_certificate(context.native_handle(), certificate.get());
    SSL_CTX_use_PrivateKey(context.native_handle(), key.get());
    return context;
}

// What the fake server does other than play along. A point in the conversation
// is the start of what the client said: "" is the greeting, "." the end of the
// message, "(username)" and "(password)" the two answers to AUTH LOGIN.
struct Behaviour {
    bool tlsFromTheStart = false;
    std::map<std::string, std::string> answers = {};
    std::optional<std::string> goQuietAt = std::nullopt;
    std::optional<std::string> hangUpAt = std::nullopt;
    // Takes the connection and says nothing at all, not even TLS.
    bool silent = false;
};

// Takes one connection and plays a mail server until the client hangs up.
class FakeMailServer {
public:
    explicit FakeMailServer(Behaviour behaviour)
        : behaviour_(std::move(behaviour)), thread_([this] { Serve(); }) {}
    ~FakeMailServer() { Finish(); }
    FakeMailServer(const FakeMailServer&) = delete;
    FakeMailServer& operator=(const FakeMailServer&) = delete;

    unsigned int Port() const { return port_; }

    // Everything the client said, once it has hung up.
    const std::string& Transcript() {
        Finish();
        return transcript_;
    }

private:
    void Finish() {
        if (!thread_.joinable()) return;
        // Wakes a server no client ever came to. One that has its client never
        // looks at a second connection.
        boost::system::error_code ignored;
        boost::asio::io_context io;
        tcp::socket nobody(io);
        nobody.connect(tcp::endpoint(boost::asio::ip::address_v4::loopback(),
                                     static_cast<unsigned short>(port_)), ignored);
        nobody.close(ignored);
        thread_.join();
    }

    void Serve() {
        try {
            acceptor_.accept(socket_);
            if (behaviour_.silent) {
                WaitForHangUp();
            } else {
                Converse();
            }
        }
        catch (const std::exception&) {
            // The client hung up, which is how every conversation ends.
        }
        boost::system::error_code ignored;
        socket_.close(ignored);
    }

    void Converse() {
        std::string buffer;
        if (!behaviour_.tlsFromTheStart) {
            if (!Talk(socket_, buffer, /*greet=*/true)) return;
            transcript_ += "(TLS)\n";
        }
        boost::asio::ssl::stream<tcp::socket&> stream(socket_, tls_);
        stream.handshake(boost::asio::ssl::stream_base::server);
        Talk(stream, buffer, /*greet=*/behaviour_.tlsFromTheStart);
    }

    void WaitForHangUp() {
        char bytes[256];
        boost::system::error_code error;
        while (!error) socket_.read_some(boost::asio::buffer(bytes), error);
    }

    // True when the client asked for TLS and was told to go ahead.
    template <typename Stream>
    bool Talk(Stream& stream, std::string& buffer, bool greet) {
        if (greet && !Answer(stream, "", "220 fake ready")) return false;
        int signInAnswers = 0;
        while (true) {
            const std::string line = ReadUntil(stream, buffer, "\r\n");
            transcript_ += line;
            if (signInAnswers == 2) {
                --signInAnswers;
                if (!Answer(stream, "(username)", "334 more")) return false;
            } else if (signInAnswers == 1) {
                --signInAnswers;
                if (!Answer(stream, "(password)", "235 welcome")) return false;
            } else if (line.starts_with("EHLO") || line.starts_with("HELO")) {
                if (!Answer(stream, line, "250-fake\r\n250 AUTH LOGIN")) return false;
            } else if (line.starts_with("AUTH LOGIN")) {
                signInAnswers = 2;
                if (!Answer(stream, line, "334 go on")) return false;
            } else if (line.starts_with("STARTTLS")) {
                return Answer(stream, line, "220 go ahead");
            } else if (line.starts_with("DATA")) {
                if (!Answer(stream, line, "354 go on")) return false;
                transcript_ += ReadUntil(stream, buffer, "\r\n.\r\n");
                if (!Answer(stream, ".", "250 queued")) return false;
            } else if (!Answer(stream, line, "250 ok")) {
                return false;
            }
        }
    }

    template <typename Stream>
    static std::string ReadUntil(Stream& stream, std::string& buffer, const std::string& end) {
        const std::size_t length =
            boost::asio::read_until(stream, boost::asio::dynamic_buffer(buffer), end);
        std::string text = buffer.substr(0, length);
        buffer.erase(0, length);
        return text;
    }

    // False when the conversation is over.
    template <typename Stream>
    bool Answer(Stream& stream, const std::string& said, std::string answer) {
        const auto isHere = [&said](const std::string& point) {
            return point.empty() ? said.empty() : said.starts_with(point);
        };
        if (behaviour_.goQuietAt && isHere(*behaviour_.goQuietAt)) {
            WaitForHangUp();
            return false;
        }
        if (behaviour_.hangUpAt && isHere(*behaviour_.hangUpAt)) return false;
        for (const auto& [point, other] : behaviour_.answers) {
            if (isHere(point)) answer = other;
        }
        boost::asio::write(stream, boost::asio::buffer(answer + "\r\n"));
        return true;
    }

    Behaviour behaviour_;
    boost::asio::io_context io_;
    tcp::acceptor acceptor_{io_, tcp::endpoint(boost::asio::ip::address_v4::loopback(), 0)};
    unsigned int port_ = acceptor_.local_endpoint().port();
    tcp::socket socket_{io_};
    boost::asio::ssl::context tls_ = MakeServerTls();
    std::string transcript_;
    std::thread thread_;  // last: it uses everything above
};

constexpr MailAuthMethod kLogin = MailAuthMethod::MAIL_AUTH_METHOD_LOGIN;
constexpr MailAuthMethod kStartTls = MailAuthMethod::MAIL_AUTH_METHOD_TLS;

MailMessage MakeMessage() {
    MailMessage message(MailAddress{"Studio", "studio@example.com"},
                        MailAddressList{{"Alice", "alice@example.com"}, {"", "bob@example.com"}});
    message.SetSubject("Hello");
    message.SetBodyText("First line\r\n.dotted\r\n");
    return message;
}

MailHelperPtr MakeHelper(const FakeMailServer& server, MailAuthMethod method,
                         std::chrono::milliseconds timeout = 20s) {
    return MakeMailHelper("127.0.0.1", server.Port(), "smtp-user", "smtp-secret", method, timeout);
}

// What sending threw: MailNotSentError's text, or nullopt for any other
// exception, which is left in `other`, or none.
std::optional<std::string> NotSentText(
    MailHelper& helper, const MailMessage& message, std::exception_ptr* other = nullptr) {
    try {
        helper.SendMail(message);
    }
    catch (const MailNotSentError& e) {
        return e.what();
    }
    catch (...) {
        if (other != nullptr) *other = std::current_exception();
    }
    return std::nullopt;
}

// How SendMail sent an email before added headers and time limits: mailio's
// message, over mailio's connection. The present one is held against it.
void SendAsBefore(unsigned int port, const MailMessage& message, MailAuthMethod method) {
    mailio::message msg;
    msg.from(mailio::mail_address(message.GetFrom().name, message.GetFrom().address));
    for (const auto& to : message.GetTo()) {
        msg.add_recipient(mailio::mail_address(to.name, to.address));
    }
    msg.subject(message.GetSubject());
    if (!message.GetBodyHtml().empty()) {
        msg.content_type(mailio::message::media_type_t::TEXT, "html", "utf-8");
        msg.content(message.GetBodyHtml());
    } else {
        msg.content_type(mailio::message::media_type_t::TEXT, "plain", "utf-8");
        msg.content(message.GetBodyText());
    }
    if (!message.GetAttachments().empty()) {
        std::list<std::tuple<std::istream&, mailio::string_t, mailio::message::content_type_t>> list;
        std::vector<std::istringstream> streams;
        streams.reserve(message.GetAttachments().size());
        for (const auto& attachment : message.GetAttachments()) {
            streams.emplace_back(attachment.content);
            list.emplace_back(streams.back(), attachment.filename,
                mailio::message::content_type_t(
                    mailio::message::media_type_t::TEXT, attachment.contentType));
        }
        msg.attach(list);
    }
    mailio::smtps connection("127.0.0.1", port);
    connection.authenticate("smtp-user", "smtp-secret",
        method == kLogin ? mailio::smtps::auth_method_t::LOGIN
                         : mailio::smtps::auth_method_t::START_TLS);
    connection.submit(msg);
}

// Takes out what differs between any two emails: the time, and the random
// boundary between a message's parts.
std::string Steady(std::string transcript) {
    std::size_t start = transcript.find("Date: ");
    if (start != std::string::npos) {
        transcript.replace(start, transcript.find("\r\n", start) - start, "Date: now");
    }
    const std::string mark = "boundary=\"";
    start = transcript.find(mark);
    if (start != std::string::npos) {
        start += mark.size();
        const std::string boundary =
            transcript.substr(start, transcript.find('"', start) - start);
        for (std::size_t at = transcript.find(boundary); at != std::string::npos;
             at = transcript.find(boundary, at + 1)) {
            transcript.replace(at, boundary.size(), "B");
        }
    }
    return transcript;
}

TEST(MailHelperTransportTest, AnEmailIsWhatItWasBeforeByteForByte) {
    const MailMessage plain = MakeMessage();
    MailMessage html = MakeMessage();
    html.SetBodyHtml("<h1>Hi</h1>\r\n<p>There</p>\r\n.\r\n");
    MailMessage attachment = html;
    attachment.AddAttachment("booking.ics", "BEGIN:VCALENDAR\r\n.x\r\nEND:VCALENDAR\r\n", "calendar");
    MailMessage noSubject = MakeMessage();
    noSubject.SetSubject("");
    for (const MailMessage& message : {plain, html, attachment, noSubject}) {
        for (const MailAuthMethod method : {kLogin, kStartTls}) {
            FakeMailServer before(Behaviour{.tlsFromTheStart = method == kLogin});
            SendAsBefore(before.Port(), message, method);
            FakeMailServer now(Behaviour{.tlsFromTheStart = method == kLogin});
            MakeHelper(now, method)->SendMail(message);
            // The whole conversation, sign-in and goodbye included.
            EXPECT_EQ(Steady(now.Transcript()), Steady(before.Transcript()));
            EXPECT_THAT(now.Transcript(), HasSubstr("RCPT TO: <bob@example.com>\r\n"));
            EXPECT_THAT(now.Transcript(), HasSubstr("\r\n.\r\nQUIT\r\n"));
        }
    }
}

TEST(MailHelperTransportTest, ALongHeaderArrivesUnbroken) {
    MailMessage message = MakeMessage();
    const std::string value = "<https://studio.example/u?t=" + std::string(271, 'a') + ">";
    ASSERT_EQ(value.size(), 300u);
    message.AddHeader("List-Unsubscribe", value);
    message.AddHeader("List-Unsubscribe-Post", "List-Unsubscribe=One-Click");
    FakeMailServer server(Behaviour{});
    MakeHelper(server, kStartTls)->SendMail(message);
    EXPECT_THAT(server.Transcript(),
                HasSubstr("DATA\r\nList-Unsubscribe: " + value + "\r\n"
                          "List-Unsubscribe-Post: List-Unsubscribe=One-Click\r\nFrom: "));
}

TEST(MailHelperTransportTest, ABigMessageArrivesWhole) {
    MailMessage message = MakeMessage();
    std::string body;
    for (int i = 0; body.size() < 300000; ++i) body += "line " + std::to_string(i) + "\r\n";
    message.SetBodyText(body);
    FakeMailServer server(Behaviour{.tlsFromTheStart = true});
    MakeHelper(server, kLogin)->SendMail(message);
    EXPECT_NE(server.Transcript().find("\r\n\r\n" + body), std::string::npos);
}

TEST(MailHelperTransportTest, ALongPasswordIsSentWhole) {
    // 99 characters are 132 in base64: 33 times the four that "ppp" becomes.
    FakeMailServer server(Behaviour{});
    MakeMailHelper("127.0.0.1", server.Port(), "u", std::string(99, 'p'), kStartTls, 20s)
        ->SendMail(MakeMessage());
    std::string encoded;
    for (int i = 0; i < 33; ++i) encoded += "cHBw";
    EXPECT_THAT(server.Transcript(), HasSubstr("\r\n" + encoded + "\r\n"));
}

// ---- nothing was sent ----

TEST(MailHelperTransportTest, AServerThatIsntThereMeansNotSent) {
    unsigned int port = 0;
    {
        // A port that was free a moment ago.
        boost::asio::io_context io;
        tcp::acceptor acceptor(io, tcp::endpoint(boost::asio::ip::address_v4::loopback(), 0));
        port = acceptor.local_endpoint().port();
    }
    MailHelperPtr helper = MakeMailHelper("127.0.0.1", port, "u", "p", kLogin, 20s);
    const std::optional<std::string> text = NotSentText(*helper, MakeMessage());
    ASSERT_TRUE(text.has_value());
    EXPECT_THAT(*text, HasSubstr("Server connecting failed."));
}

TEST(MailHelperTransportTest, AServerThatClosesDuringSignInMeansNotSent) {
    for (const char* point : {"", "EHLO", "STARTTLS", "AUTH LOGIN", "(username)", "(password)"}) {
        FakeMailServer server(Behaviour{.hangUpAt = point});
        EXPECT_TRUE(NotSentText(*MakeHelper(server, kStartTls), MakeMessage()).has_value()) << point;
        EXPECT_THAT(server.Transcript(), Not(HasSubstr("MAIL FROM"))) << point;
    }
}

TEST(MailHelperTransportTest, ASilentServerMeansNotSentWithinTheTimeout) {
    // Silent from the start: with TLS from the first byte it is the handshake
    // that waits, otherwise the greeting. Then quiet partway through signing in.
    struct Case {
        Behaviour behaviour;
        MailAuthMethod method;
        std::chrono::milliseconds timeout;
        const char* text;
    };
    const std::vector<Case> cases = {
        {Behaviour{.silent = true}, kLogin, 300ms, "Switching to SSL timed out."},
        {Behaviour{.silent = true}, kStartTls, 300ms, "Network receiving timed out."},
        {Behaviour{.goQuietAt = "(password)"}, kStartTls, 1500ms, "Network receiving timed out."},
        {Behaviour{.tlsFromTheStart = true, .goQuietAt = "EHLO"}, kLogin, 1500ms,
         "Network receiving timed out."},
    };
    for (const Case& c : cases) {
        FakeMailServer server(c.behaviour);
        MailHelperPtr helper = MakeHelper(server, c.method, c.timeout);
        const auto start = std::chrono::steady_clock::now();
        const std::optional<std::string> text = NotSentText(*helper, MakeMessage());
        const auto took = std::chrono::steady_clock::now() - start;
        ASSERT_TRUE(text.has_value()) << c.text;
        EXPECT_THAT(*text, HasSubstr(c.text));
        EXPECT_LT(took, 15s) << c.text;
    }
}

TEST(MailHelperTransportTest, ARefusedSignInMeansNotSentAndSaysWhy) {
    const std::vector<std::pair<std::string, std::string>> cases = {
        {"", "Connection rejection."},
        {"STARTTLS", "Start tls refused by server."},
        {"AUTH LOGIN", "Authentication rejection."},
        {"(username)", "Username rejection."},
        {"(password)", "Password rejection."},
    };
    for (const auto& [point, mailioText] : cases) {
        FakeMailServer server(Behaviour{.answers = {{point, "535 not today"}}});
        const std::optional<std::string> text =
            NotSentText(*MakeHelper(server, kStartTls), MakeMessage());
        ASSERT_TRUE(text.has_value()) << point;
        // mailio's own message, and the server's.
        EXPECT_THAT(*text, HasSubstr(mailioText));
        EXPECT_THAT(*text, HasSubstr("not today"));
        // What was sent to sign in isn't repeated.
        EXPECT_THAT(*text, Not(HasSubstr("smtp-secret")));
    }
    // Something that isn't a mail server.
    FakeMailServer notMail(Behaviour{.answers = {{"", "SSH-2.0-OpenSSH"}}});
    EXPECT_TRUE(NotSentText(*MakeHelper(notMail, kStartTls), MakeMessage()).has_value());
}

TEST(MailHelperTransportTest, AServerThatOnlyKnowsHeloIsStillUsed) {
    FakeMailServer server(Behaviour{.answers = {{"EHLO", "502 what?"}}});
    MakeHelper(server, kStartTls)->SendMail(MakeMessage());
    EXPECT_THAT(server.Transcript(), HasSubstr("HELO "));
    EXPECT_THAT(server.Transcript(), HasSubstr("DATA\r\n"));
}

// ---- it may have been sent ----

bool IsBeforeMessage(const std::exception& e) {
    return dynamic_cast<const FailedBeforeMessage*>(&e) != nullptr;
}

TEST(MailHelperTransportTest, ARefusalAfterSignInIsMailiosOwnError) {
    const std::vector<std::pair<std::string, std::string>> cases = {
        {"MAIL FROM", "Mail sender rejection."},
        {"RCPT TO: <bob", "Mail recipient rejection."},
        {"DATA", "Mail message rejection."},
        {".", "Mail message rejection."},
    };
    for (const auto& [point, mailioText] : cases) {
        FakeMailServer server(Behaviour{.answers = {{point, "550 no"}}});
        std::exception_ptr thrown;
        EXPECT_FALSE(NotSentText(*MakeHelper(server, kStartTls), MakeMessage(), &thrown)) << point;
        ASSERT_TRUE(thrown) << point;
        try {
            std::rethrow_exception(thrown);
        }
        catch (const mailio::smtp_error& e) {
            EXPECT_EQ(std::string(e.what()), mailioText);
            EXPECT_EQ(e.details(), "no");
            // Only the last refusal can be for what the message says.
            EXPECT_EQ(IsBeforeMessage(e), point != ".") << point;
        }
        catch (const std::exception& e) {
            ADD_FAILURE() << point << ": " << e.what();
        }
    }
}

TEST(MailHelperTransportTest, LosingTheServerAfterSignInIsNeverNotSent) {
    std::vector<Behaviour> behaviours;
    for (const char* point : {"MAIL FROM", "RCPT TO", "DATA", "."}) {
        behaviours.push_back(Behaviour{.hangUpAt = point});
    }
    for (const char* point : {"MAIL FROM", "."}) {
        behaviours.push_back(Behaviour{.goQuietAt = point});
    }
    for (const Behaviour& behaviour : behaviours) {
        const bool quiet = behaviour.goQuietAt.has_value();
        const std::string point = quiet ? *behaviour.goQuietAt : *behaviour.hangUpAt;
        FakeMailServer server(behaviour);
        std::exception_ptr thrown;
        EXPECT_FALSE(NotSentText(
            *MakeHelper(server, kStartTls, quiet ? 1500ms : 20s), MakeMessage(), &thrown))
            << point << quiet;
        ASSERT_TRUE(thrown) << point << quiet;
        try {
            std::rethrow_exception(thrown);
        }
        catch (const mailio::dialog_error& e) {
            EXPECT_EQ(IsBeforeMessage(e), point != ".") << point << quiet;
        }
        catch (const std::exception& e) {
            ADD_FAILURE() << point << quiet << ": " << e.what();
        }
    }
}

TEST(MailHelperTransportTest, AnAddressCannotAddACommand) {
    FakeMailServer server(Behaviour{});
    {
        SmtpSession session(
            SmtpServer{"127.0.0.1", server.Port(), SmtpSecurity::StartTls, "u", "p"}, 20s);
        EXPECT_THROW(session.Deliver("a@example.com", {"b@example.com>\r\nRCPT TO: <c@example.com"},
                                     "x"), std::invalid_argument);
        EXPECT_THROW(session.Deliver("a@example.com\n", {"b@example.com"}, "x"),
                     std::invalid_argument);
    }
    EXPECT_THAT(server.Transcript(), Not(HasSubstr("MAIL FROM")));
}

// Two at once, one of them held up: neither gets in the other's way.
TEST(MailHelperTransportTest, ASilentServerDoesNotHoldUpAnotherEmail) {
    FakeMailServer silent(Behaviour{.silent = true});
    FakeMailServer good(Behaviour{});
    std::atomic<bool> gaveUp = false;
    std::optional<std::string> notSent;
    std::thread held([&] {
        notSent = NotSentText(*MakeHelper(silent, kLogin, 3000ms), MakeMessage());
        gaveUp = true;
    });
    EXPECT_NO_THROW(MakeHelper(good, kStartTls)->SendMail(MakeMessage()));
    EXPECT_FALSE(gaveUp);
    held.join();
    EXPECT_TRUE(notSent.has_value());
}

}  // namespace
}  // namespace Mail
