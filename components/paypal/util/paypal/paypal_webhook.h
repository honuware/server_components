#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "paypal_client.h"
#include "util/json_value.h"

namespace PayPal {

// Phase 26.1 (VAMP parity G19): PayPal's webhook, as far as the framework
// goes. PayPal signs each event with a certificate of its own, so the check
// isn't an HMAC we make: PayPalExtras::VerifyWebhook has PayPal say whether the
// event, with the headers it came with, is one it sent for our webhook ID. What
// is here is reading those headers, reading the event, and the handler an app
// registers to hear about a verified one.

// PayPal's own header names (HTTP header names are case-insensitive).
inline constexpr std::string_view kTransmissionIdHeader = "PAYPAL-TRANSMISSION-ID";
inline constexpr std::string_view kTransmissionTimeHeader = "PAYPAL-TRANSMISSION-TIME";
inline constexpr std::string_view kTransmissionSigHeader = "PAYPAL-TRANSMISSION-SIG";
inline constexpr std::string_view kCertUrlHeader = "PAYPAL-CERT-URL";
inline constexpr std::string_view kAuthAlgoHeader = "PAYPAL-AUTH-ALGO";

// True for a certificate address that is plausibly PayPal's: https, on a host
// that is paypal.com or under it, with no user-info (`https://paypal.com@evil`)
// and no port. PayPal does its own check of the certificate; this one keeps a
// request that is plainly not PayPal's from costing us a call to PayPal.
bool IsPayPalCertUrl(std::string_view certUrl);

// The parts of an event we act on.
struct WebhookEvent {
    std::string id;            // "WH-..."
    std::string eventType;     // "PAYMENT.CAPTURE.COMPLETED"
    std::string resourceType;  // "capture"
    std::string createTime;    // "2026-12-20T10:00:00.000Z", as PayPal wrote it
    // The `resource`: the capture, refund, payment token, ... itself.
    Json::Value resource;
};

// nullopt when `body` is not an event (not JSON, or no id or event_type).
std::optional<WebhookEvent> ParseWebhookEvent(std::string_view body);

// What the app implements to hear about a verified event. Registered with
// WebApp::SetService<WebhookEventHandler>; the framework's endpoint calls it
// after PayPal has said the event is genuine.
class WebhookEventHandler {
public:
    virtual ~WebhookEventHandler() = default;
    // Throwing makes the endpoint answer 500, so PayPal retries the event.
    virtual void HandleEvent(const WebhookEvent& event) = 0;
};

}  // namespace PayPal
