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
// Every request counts towards a limit per email address and per IP
// (LoginGate::CheckBeforeRegister), whether or not it makes an account. Over
// it, the answer is /api/forgot_password's 429, the same whether or not the
// address has an account, and nothing is created or sent.
void Register(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp,
    const Json::Value& message);

}  // namespace Endpoints
