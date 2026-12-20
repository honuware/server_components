#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "util/json_value.h"

namespace AuthorizeNet {

// Phase 26.2 (VAMP parity G19): checking that a webhook really came from
// Authorize.Net.
//
// Authorize.Net signs the raw request body with the studio's signature key and
// sends `X-ANET-Signature: sha512=<hex HMAC-SHA512>`. A request is accepted
// only when that equals our own HMAC of the body. There is no timestamp in the
// signature, so a captured request can be sent again: the notification's own id
// (`notificationId`) is what a handler uses to see an event twice.
//
// The key is used as the text Authorize.Net shows. Its transaction-response
// hash is made from the key's hex-decoded bytes, and the webhook one is said not
// to be, but Authorize.Net's documentation doesn't settle it, so a request that
// doesn't match the text key is checked against the hex-decoded bytes too (when
// the key is hex). Either needs the studio's own key, so trying both doesn't
// let a forged request through.
enum class WebhookVerdict {
    Valid,
    MissingHeader,
    MalformedHeader,
    SignatureMismatch,
};

inline constexpr std::string_view kSignatureHeader = "X-ANET-Signature";

WebhookVerdict VerifyWebhookSignature(
    std::string_view payload,
    std::string_view signatureHeader,
    std::string_view signatureKey);

// The header value Authorize.Net would send for `payload`: `sha512=` and the
// upper-case hex HMAC. For tests, and for anything that must call our own
// webhook.
std::string MakeSignatureHeader(std::string_view payload, std::string_view signatureKey);

// The parts of a notification we act on.
struct WebhookEvent {
    std::string notificationId;
    std::string eventType;  // "net.authorize.payment.authcapture.created"
    std::string eventDate;  // as Authorize.Net wrote it
    std::string webhookId;
    // `payload`: the transaction, customer profile, ... itself.
    Json::Value payload;
};

// nullopt when `body` is not a notification (not JSON, or no id or event type).
std::optional<WebhookEvent> ParseWebhookEvent(std::string_view body);

// What the app implements to hear about a verified event. Registered with
// WebApp::SetService<WebhookEventHandler>; the framework's endpoint calls it
// after the signature checks out.
class WebhookEventHandler {
public:
    virtual ~WebhookEventHandler() = default;
    // Throwing makes the endpoint answer 500, so Authorize.Net retries it.
    virtual void HandleEvent(const WebhookEvent& event) = 0;
};

}  // namespace AuthorizeNet
