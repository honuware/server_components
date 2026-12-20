#pragma once

#include <cstdint>

#include <crow.h>

#include "util/json_value.h"

class EndpointAuthHelper;
class WebApp;

namespace Endpoints {

// Phase 13.2 (VAMP parity G19) -- `POST /api/stripe/webhook`.
//
// Stripe calls this when a payment, refund or saved card changes. The request
// is believed only if its `Stripe-Signature` checks out against the studio's
// webhook secret (test or live: whichever one signs it), and its timestamp is
// recent; anything else is answered 400 and goes no further. A verified event
// is handed to the app's Stripe::WebhookEventHandler (registered with
// WebApp::SetService); an exception from it answers 500, so Stripe sends the
// event again. With no handler registered the event is acknowledged and
// dropped.
//
// An event whose `livemode` disagrees with the secret that signed it is
// refused, so a test-mode webhook secret can never authorise a live event.
//
// Public and exempt from the CSRF check (Stripe has no cookie): the signature
// is its authentication. `nowSeconds` is the real clock, not the test clock,
// because Stripe signs with the real one.
Json::Value PostStripeWebhook(
    WebApp& webApp,
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp,
    int64_t nowSeconds);

}  // namespace Endpoints
