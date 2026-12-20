#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "util/json_value.h"

namespace Stripe {

// Phase 13.2 (VAMP parity G19): checking that a webhook really came from Stripe.
//
// Stripe signs the raw request body with the endpoint's webhook secret and
// sends `Stripe-Signature: t=<unix seconds>,v1=<hex HMAC-SHA256>[,v1=...]`. The
// signed text is `<t>.<body>`. A request is accepted only when some v1 matches
// our own HMAC of it AND t is within the tolerance of now, so a captured
// request can't be replayed later.
enum class WebhookVerdict {
    Valid,
    MissingHeader,
    MalformedHeader,
    TimestampOutsideTolerance,
    SignatureMismatch,
};

// How far a signature's timestamp may be from now, either way.
inline constexpr int64_t kWebhookToleranceSeconds = 300;

WebhookVerdict VerifyWebhookSignature(
    std::string_view payload,
    std::string_view signatureHeader,
    std::string_view webhookSecret,
    int64_t nowSeconds,
    int64_t toleranceSeconds = kWebhookToleranceSeconds);

// The v1 signature Stripe would send for `payload` at `timestampSeconds`, as
// the full header value. For tests, and for anything that must call our own
// webhook.
std::string MakeSignatureHeader(
    std::string_view payload, std::string_view webhookSecret, int64_t timestampSeconds);

// The parts of an event we act on.
struct WebhookEvent {
    std::string id;
    std::string type;  // "payment_intent.succeeded"
    bool livemode = false;
    int64_t createdSeconds = 0;
    // data.object: the PaymentIntent, SetupIntent, Refund, ... itself.
    Json::Value object;
};

// nullopt when `body` is not an event (not JSON, or no id or type).
std::optional<WebhookEvent> ParseWebhookEvent(std::string_view body);

// What the app implements to hear about a verified event. Registered with
// WebApp::SetService<WebhookEventHandler>; the framework's endpoint calls it
// after the signature checks out.
class WebhookEventHandler {
public:
    virtual ~WebhookEventHandler() = default;
    // Throwing makes the endpoint answer 500, so Stripe retries the event.
    virtual void HandleEvent(const WebhookEvent& event) = 0;
};

}  // namespace Stripe
