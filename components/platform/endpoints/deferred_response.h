#pragma once

#include <atomic>
#include <functional>

#include <crow.h>

namespace Endpoints {

// Answers a request after its handler has returned, from any thread, so a wait
// of seconds doesn't hold one of the web server's threads (each serves many
// connections).
//
//   auto deferred = std::make_shared<DeferredResponse>(req, resp);
//   if (!pool->TrySubmit([deferred] { deferred->Finish(...); }, ...)) {
//       deferred->Release();
//       ... answer resp here, as usual, and call resp.end()
//   }
//   // Otherwise return without touching resp again, and without resp.end().
//
// The request itself is only the handler's: copy what the other thread needs
// (LiveRequest).
//
// Finish must come before the web server is destroyed. Without a server (a test
// calling handle_full) it answers at once, on the calling thread.
class DeferredResponse {
public:
    DeferredResponse(const crow::request& request, crow::response& response);
    DeferredResponse(const DeferredResponse&) = delete;
    DeferredResponse& operator=(const DeferredResponse&) = delete;
    // Answers 503 if nothing else has: a browser must never wait for ever.
    ~DeferredResponse();

    // Sends the answer: its code, body and headers, with the headers the handler
    // had set. Only the first call counts. If the browser has gone, nothing is
    // sent.
    void Finish(crow::response answer);

    // Leaves the response to the handler after all.
    void Release();

private:
    std::atomic<bool> done_{false};
    crow::response& response_;
    asio::io_context* const ioContext_;
    // Holds the connection. Crow drops its own hold halfway through sending an
    // answer, which is fine on its usual path and not on this one.
    std::function<void()> connection_;
};

}  // namespace Endpoints
