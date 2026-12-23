#include "smtp_session.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <stdexcept>
#include <string_view>
#include <utility>

#include <boost/asio/buffer.hpp>
#include <boost/asio/connect.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/host_name.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/asio/write.hpp>
#include <mailio/smtp.hpp>
#include <openssl/evp.h>

#include "mail_helper.h"

namespace Mail {

namespace {

using boost::asio::ip::tcp;
using Clock = std::chrono::steady_clock;

// More than any real answer, so a server can't fill the memory with one.
constexpr std::size_t kMaxReplyLineLength = 64 * 1024;
// The message goes out in pieces, each with its own time limit, so a big
// attachment on a slow line isn't taken for a server that stopped listening.
constexpr std::size_t kSendPieceLength = 64 * 1024;
// Goodbye isn't worth waiting for.
constexpr std::chrono::milliseconds kQuitTimeout{2000};

struct Reply {
    int code = 0;
    std::string text;
};

bool IsCompletion(const Reply& reply) { return reply.code / 100 == 2; }
bool IsIntermediate(const Reply& reply) { return reply.code / 100 == 3; }

std::string Base64(const std::string& text) {
    std::string encoded(4 * ((text.size() + 2) / 3) + 1, '\0');
    const int length = EVP_EncodeBlock(
        reinterpret_cast<unsigned char*>(encoded.data()),
        reinterpret_cast<const unsigned char*>(text.data()), static_cast<int>(text.size()));
    encoded.resize(static_cast<std::size_t>(length));
    return encoded;
}

void RequireOneLine(const std::string& address) {
    if (std::any_of(address.begin(), address.end(), [](char c) {
            return static_cast<unsigned char>(c) < 0x20 || c == 0x7f;
        })) {
        throw std::invalid_argument("SmtpSession - an address has a control character.");
    }
}

// mailio's error as it was, and a FailedBeforeMessage.
template <typename Error>
class BeforeMessage : public Error, public FailedBeforeMessage {
public:
    explicit BeforeMessage(const Error& error) : Error(error) {}
};

}  // namespace

class SmtpSession::Connection {
public:
    explicit Connection(std::chrono::milliseconds timeout)
        : timeout_(timeout), sslContext_(boost::asio::ssl::context::sslv23) {
        // As mailio does: encrypted, but the certificate isn't checked.
        sslContext_.set_verify_mode(boost::asio::ssl::verify_none);
        StartClock(timeout_);
    }

    // Leaves the clock alone, so all of it shares the one the constructor set.
    void SignIn(const SmtpServer& server) {
        Connect(server.host, server.port);
        if (server.security == SmtpSecurity::Tls) {
            StartTls();
        }
        const Reply greeting = ReadReply();
        if (greeting.code != 220) {
            throw mailio::smtp_error("Connection rejection.", greeting.text);
        }
        Hello();
        if (server.security == SmtpSecurity::StartTls) {
            const Reply reply = Ask("STARTTLS");
            if (reply.code != 220) {
                throw mailio::smtp_error("Start tls refused by server.", reply.text);
            }
            // Anything already here came unencrypted, from who knows whom.
            received_.clear();
            StartTls();
            Hello();
        }
        Reply reply = Ask("AUTH LOGIN");
        if (!IsIntermediate(reply)) {
            throw mailio::smtp_error("Authentication rejection.", reply.text);
        }
        reply = Ask(Base64(server.username));
        if (!IsIntermediate(reply)) {
            throw mailio::smtp_error("Username rejection.", reply.text);
        }
        reply = Ask(Base64(server.password));
        if (!IsCompletion(reply)) {
            throw mailio::smtp_error("Password rejection.", reply.text);
        }
    }

    // Everything before the message: who it is from, who it is for, and whether
    // the server will take it.
    void Announce(const std::string& from, const std::vector<std::string>& recipients) {
        Reply reply = AskInTime("MAIL FROM: <" + from + ">");
        if (!IsCompletion(reply)) {
            throw mailio::smtp_error("Mail sender rejection.", reply.text);
        }
        for (const std::string& recipient : recipients) {
            reply = AskInTime("RCPT TO: <" + recipient + ">");
            if (!IsCompletion(reply)) {
                throw mailio::smtp_error("Mail recipient rejection.", reply.text);
            }
        }
        reply = AskInTime("DATA");
        if (!IsIntermediate(reply)) {
            throw mailio::smtp_error("Mail message rejection.", reply.text);
        }
    }

    void SendMessage(const std::string& text) {
        const std::string_view message = text;
        for (std::size_t at = 0; at < message.size(); at += kSendPieceLength) {
            StartClock(timeout_);
            Send(message.substr(at, kSendPieceLength));
        }
        // The line break ends the message's last line; the dot ends the message.
        const Reply reply = AskInTime("\r\n.");
        if (!IsCompletion(reply)) {
            throw mailio::smtp_error("Mail message rejection.", reply.text);
        }
    }

    void Quit() noexcept {
        if (broken_) {
            return;
        }
        try {
            StartClock(std::min(timeout_, kQuitTimeout));
            Send("QUIT\r\n");
        }
        catch (...) {
            // The message is already delivered, or already refused.
        }
    }

private:
    void StartClock(std::chrono::milliseconds time) { deadline_ = Clock::now() + time; }

    // Runs one asynchronous step to its end or the deadline. `start` is given
    // the handler to call when it is done.
    template <typename Start>
    void Run(const Start& start, const char* failed, const char* timedOut) {
        boost::system::error_code result;
        bool done = false;
        start([&result, &done](const boost::system::error_code& error, const auto&...) {
            result = error;
            done = true;
        });
        io_.restart();
        io_.run_until(deadline_);
        if (!done) {
            // Give the step up, then let its handler run while the variables it
            // refers to are still here.
            broken_ = true;
            boost::system::error_code ignored;
            socket_.close(ignored);
            resolver_.cancel();
            io_.restart();
            io_.run();
            throw mailio::dialog_error(timedOut, "The mail server took too long to answer.");
        }
        if (result) {
            broken_ = true;
            throw mailio::dialog_error(failed, result.message());
        }
    }

    // `use` with the stream as it is now: plain, or TLS over the same socket.
    template <typename Use>
    void WithStream(const Use& use) {
        if (tls_) {
            use(*tls_);
        } else {
            use(socket_);
        }
    }

    void Connect(const std::string& host, unsigned int port) {
        tcp::resolver::results_type endpoints;
        Run([&](auto done) {
                resolver_.async_resolve(
                    host, std::to_string(port),
                    [&endpoints, done](const boost::system::error_code& error,
                                       tcp::resolver::results_type found) mutable {
                        endpoints = std::move(found);
                        done(error);
                    });
            },
            "Server connecting failed.", "Network connecting timed out.");
        Run([&](auto done) { boost::asio::async_connect(socket_, endpoints, done); },
            "Server connecting failed.", "Network connecting timed out.");
    }

    void StartTls() {
        tls_ = std::make_unique<boost::asio::ssl::stream<tcp::socket&>>(socket_, sslContext_);
        Run([&](auto done) {
                tls_->async_handshake(boost::asio::ssl::stream_base::client, done);
            },
            "Switching to SSL failed.", "Switching to SSL timed out.");
    }

    void Hello() {
        const std::string name = boost::asio::ip::host_name();
        if (IsCompletion(Ask("EHLO " + name))) {
            return;
        }
        const Reply reply = Ask("HELO " + name);
        if (!IsCompletion(reply)) {
            throw mailio::smtp_error("Initial message rejection.", reply.text);
        }
    }

    Reply AskInTime(const std::string& line) {
        StartClock(timeout_);
        return Ask(line);
    }

    Reply Ask(const std::string& line) {
        Send(line + "\r\n");
        return ReadReply();
    }

    void Send(std::string_view bytes) {
        WithStream([&](auto& stream) {
            Run([&](auto done) {
                    boost::asio::async_write(
                        stream, boost::asio::buffer(bytes.data(), bytes.size()), done);
                },
                "Network sending failed.", "Network sending timed out.");
        });
    }

    std::string ReadLine() {
        WithStream([&](auto& stream) {
            Run([&](auto done) {
                    boost::asio::async_read_until(
                        stream, boost::asio::dynamic_buffer(received_, kMaxReplyLineLength),
                        '\n', done);
                },
                "Network receiving failed.", "Network receiving timed out.");
        });
        const std::size_t end = received_.find('\n');
        std::string line = received_.substr(0, end);
        received_.erase(0, end + 1);
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        return line;
    }

    // Reads "250-..." lines up to the last, "250 ...", and gives its code and text.
    Reply ReadReply() {
        while (true) {
            const std::string line = ReadLine();
            if (line.size() < 3 || !std::all_of(line.begin(), line.begin() + 3, [](char c) {
                    return std::isdigit(static_cast<unsigned char>(c)) != 0;
                })) {
                broken_ = true;
                throw mailio::smtp_error("Parsing server failure.", "");
            }
            if (line.size() == 3 || line[3] != '-') {
                return Reply{std::stoi(line.substr(0, 3)),
                             line.size() > 4 ? line.substr(4) : std::string()};
            }
        }
    }

    std::chrono::milliseconds timeout_;
    Clock::time_point deadline_;
    // Nothing more can be said on this connection.
    bool broken_ = false;
    std::string received_;
    boost::asio::io_context io_;
    tcp::resolver resolver_{io_};
    tcp::socket socket_{io_};
    boost::asio::ssl::context sslContext_;
    std::unique_ptr<boost::asio::ssl::stream<tcp::socket&>> tls_;
};

SmtpSession::SmtpSession(const SmtpServer& server, std::chrono::milliseconds timeout) {
    try {
        connection_ = std::make_unique<Connection>(timeout);
        connection_->SignIn(server);
    }
    catch (const mailio::dialog_error& e) {
        if (connection_) {
            connection_->Quit();
        }
        const std::string details = e.details();
        throw MailNotSentError(
            std::string("The email was not sent: ") + e.what() +
            (details.empty() ? "" : " (" + details + ")"));
    }
    catch (const std::exception& e) {
        throw MailNotSentError(std::string("The email was not sent: ") + e.what());
    }
}

SmtpSession::~SmtpSession() {
    connection_->Quit();
}

void SmtpSession::Deliver(const std::string& from, const std::vector<std::string>& recipients,
                          const std::string& text) {
    RequireOneLine(from);
    for (const std::string& recipient : recipients) {
        RequireOneLine(recipient);
    }
    try {
        connection_->Announce(from, recipients);
    }
    catch (const mailio::smtp_error& e) {
        throw BeforeMessage<mailio::smtp_error>(e);
    }
    catch (const mailio::dialog_error& e) {
        throw BeforeMessage<mailio::dialog_error>(e);
    }
    connection_->SendMessage(text);
}

}  // namespace Mail
