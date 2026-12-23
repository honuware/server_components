#pragma once

#include <chrono>
#include <memory>
#include <string>
#include <vector>

// NOTE: no Boost.Asio here, for the reason util/thread_pool.h gives.

namespace Mail {

enum class SmtpSecurity {
    Tls,       // TLS from the first byte (port 465)
    StartTls,  // plain, then STARTTLS (port 587)
};

struct SmtpServer {
    std::string host;
    unsigned int port = 0;
    SmtpSecurity security = SmtpSecurity::Tls;
    std::string username;
    std::string password;
};

// One signed-in connection to a mail server.
//
// It says to the server exactly what mailio::smtps says, in the same order, and
// fails with mailio's own exceptions. It exists for the time limit. mailio
// 0.25.3 takes a timeout, but:
//   - its TLS handshake ignores it, so a server that takes the connection and
//     says nothing still holds the caller for good;
//   - when the timeout does pass, it leaves the read it gave up on running, with
//     references to variables that are gone, and the next email on any thread
//     writes to them;
//   - with a timeout, all of a process's connections share one event loop, so
//     two emails at once on two threads run each other's handlers.
// Here every step is timed, looking up the host's name and the handshake
// included, and each session has its own event loop. (A name lookup that has
// started can't be stopped, only waited for: the system's own limit ends it.)
class SmtpSession {
public:
    // Connects and signs in, in at most `timeout` for all of it. Throws
    // MailNotSentError, whose text has mailio's message and the server's.
    SmtpSession(const SmtpServer& server, std::chrono::milliseconds timeout);
    // Says goodbye, without waiting for the answer.
    ~SmtpSession();
    SmtpSession(const SmtpSession&) = delete;
    SmtpSession& operator=(const SmtpSession&) = delete;

    // Hands over one message, `text` being MailMessageText's. The server has
    // `timeout` for each answer. Throws mailio::smtp_error when the server
    // refuses, mailio::dialog_error when the connection fails or goes quiet, and
    // std::invalid_argument for an address with a control character in it. The
    // first two are a FailedBeforeMessage too when none of `text` had been sent.
    void Deliver(const std::string& from, const std::vector<std::string>& recipients,
                 const std::string& text);

private:
    class Connection;
    std::unique_ptr<Connection> connection_;
};

}  // namespace Mail
