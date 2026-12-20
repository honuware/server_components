#pragma once

#include <crow.h>

#include "util/json_value.h"

class EndpointAuthHelper;
class WebApp;

namespace Endpoints {

// Phase 13.3 (VAMP parity G19) -- `GET /api/payment_config`.
//
// What the browser's card form needs, from the server, so going live is a
// setting and not a rebuild: the studio's current payment processor and mode,
// that processor's PUBLIC ids (Square's application and location IDs, Stripe's
// publishable key) and the address of its script. Never a secret: the answer
// is built from the fields marked public only (see
// Payments::BuildPaymentConfigJson), and the test that pins it fails on any
// secret value appearing.
//
// Public, and reads no session (InitializeTenantOnly), like /api/page_head.
// Not cached: a studio that switches processors is on the new one at once, so
// the browser revalidates on every use.
Json::Value GetPaymentConfig(
    WebApp& webApp,
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp);

}  // namespace Endpoints
