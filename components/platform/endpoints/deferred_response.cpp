#include "endpoints/deferred_response.h"

#include <memory>
#include <utility>

#include "util/error_response.h"

namespace Endpoints {

struct ConnectionHoldTag;

}  // namespace Endpoints

// crow::response keeps the function that sends it private, but to every
// crow::Connection. This one is never a connection: it is how that function,
// which owns the connection, is copied.
template <>
class crow::Connection<Endpoints::ConnectionHoldTag, Endpoints::ConnectionHoldTag> {
public:
    static std::function<void()> HoldOf(const crow::response& response) {
        return response.complete_request_handler_;
    }
};

namespace Endpoints {

namespace {

using ConnectionHold = crow::Connection<ConnectionHoldTag, ConnectionHoldTag>;

void Send(crow::response& response, const crow::response& answer) {
    response.code = answer.code;
    response.body = answer.body;
    for (const auto& [name, value] : answer.headers) response.set_header(name, value);
    response.end();
}

}  // namespace

DeferredResponse::DeferredResponse(const crow::request& request, crow::response& response)
    : response_(response),
      ioContext_(request.io_context),
      connection_(ConnectionHold::HoldOf(response)) {
}

DeferredResponse::~DeferredResponse() {
    if (!done_.load()) Finish(ErrorResponse::ServiceUnavailable());
}

void DeferredResponse::Finish(crow::response answer) {
    if (done_.exchange(true)) return;
    if (ioContext_ == nullptr) {
        Send(response_, answer);
        return;
    }
    // On the connection's own thread, which has long returned from the handler
    // by the time it runs this. The hold goes last, there too.
    asio::post(*ioContext_,
        [&response = response_, hold = std::move(connection_),
            shared = std::make_shared<crow::response>(std::move(answer))] {
            Send(response, *shared);
        });
}

void DeferredResponse::Release() {
    done_.store(true);
    connection_ = nullptr;
}

}  // namespace Endpoints
