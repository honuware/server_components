#pragma once

#include <crow.h>

#include "endpoints/endpoint_auth_helper.h"
#include "util/json_value.h"

namespace Endpoints {

// POST /api/register with JSON body:
//   { "first_name": "...", "last_name": "...", "email": "...", "password": "..." }
// Phase 3.1 of the security review: the previous URL-path form put the
// password in the URL.
//
// Capped per address and per IP (Auth::LoginGate::CheckBeforeRegister): past
// the cap it answers 429 and neither creates an account nor sends a mail.
void Register(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp,
    const Json::Value& message);

}  // namespace Endpoints
