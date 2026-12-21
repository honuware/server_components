#pragma once

#include <crow.h>

#include "util/json_value.h"

class EndpointAuthHelper;
class WebApp;

namespace Endpoints {

// Phase 26.1 (VAMP parity G19) -- `POST /api/paypal/webhook`.
//
// PayPal calls this when a payment, refund or saved card changes. PayPal signs
// each event with a certificate of its own, so the request is believed only if
// PayPal itself says so: the event and its PAYPAL-* headers go back to PayPal's
// verify-webhook-signature call, with the studio's webhook ID, and only a
// SUCCESS counts. The studio's live and test apps are each tried (their keys
// and webhook IDs differ), and the first that verifies wins; anything else is
// answered 400 and goes no further.
//
// Cheap checks come first, so a request that is plainly not PayPal's costs no
// call to PayPal: all five headers must be there, the certificate address must
// be PayPal's, and the body must be an event.
//
// A verified event is handed to the app's PayPal::WebhookEventHandler
// (registered with WebApp::SetService); an exception from it answers 500, so
// PayPal sends the event again. With no handler registered the event is
// acknowledged and dropped. PayPal can send an event more than once, so the
// handler keeps the event's id.
//
// The calls to PayPal use the Http::HttpClient registered with
// WebApp::SetService, or a new one when there is none.
//
// Public and exempt from the CSRF check (PayPal has no cookie): PayPal's own
// verification is its authentication.
Json::Value PostPayPalWebhook(
    WebApp& webApp,
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp);

}  // namespace Endpoints
