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
// (LoginGate::CheckBeforeRegister), whether or not it makes an account, except one
// refused only for its password, which makes and sends nothing. Over
// it, the answer is /api/forgot_password's 429, the same whether or not the
// address has an account, and nothing is created or sent.
//
// A password that doesn't meet the rules (Auth::PasswordPolicy) is a 400 with
// `field` "password" and the rule's code as `constraint`, whether or not the address
// has an account.
//
// Under the limit, an address that already has an account gets the 200 a new
// one gets, and its owner an email saying they already have an account. So no
// answer here says who has one, and a page that shows "check your email" after
// a 200 is right for both. When the mail server can't be reached, or refuses the
// address or the sender, both get the same error and no account is made, so
// trying again works. When it refuses the email itself, no account is made
// either, but both get the 200: see RegisterPersonOrTellTheOwner.
void Register(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp,
    const Json::Value& message);

}  // namespace Endpoints
