#pragma once

#include <crow.h>

#include "util/json_value.h"

class EndpointAuthHelper;
class WebApp;

namespace Endpoints {

// Phase 26.2 (VAMP parity G19) -- `POST /api/authorize_net/webhook`.
//
// Authorize.Net calls this when a payment, refund or saved card changes. The
// request is believed only if its `X-ANET-Signature` (`sha512=` and the
// HMAC-SHA512 of the body) checks out against the studio's signature key (test
// or live: whichever one signs it); anything else is answered 400 and goes no
// further. A verified event is handed to the app's
// AuthorizeNet::WebhookEventHandler (registered with WebApp::SetService); an
// exception from it answers 500, so Authorize.Net sends the event again. With
// no handler registered the event is acknowledged and dropped.
//
// The signature has no timestamp, so a captured request can be sent again; the
// handler keeps each event's `notificationId` and ignores one it has seen.
//
// Public and exempt from the CSRF check (Authorize.Net has no cookie): the
// signature is its authentication.
Json::Value PostAuthorizeNetWebhook(
    WebApp& webApp,
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp);

}  // namespace Endpoints
