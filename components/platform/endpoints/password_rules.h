#pragma once

#include <string_view>

#include <crow.h>

#include "business_logic/auth/password_policy.h"
#include "util/json_value.h"

class EndpointAuthHelper;
class WebApp;

namespace Endpoints {

// GET /api/password_rules, for the pages where a password is chosen:
//   { "min_length": 15, "max_length": 128, "require_mix": false, "check_leaked": true }
//
// Public, and reads no session (InitializeTenantOnly). Not cached, so a page
// shows a setting the studio has just changed.
Json::Value GetPasswordRules(
    WebApp& webApp,
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp);

// The rules of the request's own studio, for every route that sets a password a
// person chose. Reads the settings in a transaction of its own; call it, and
// PasswordPolicy::Check, with none open.
//
// It asks Pwned Passwords about leaks, or the Auth::LeakedPasswordChecker
// registered with WebApp::SetService.
Auth::PasswordPolicy MakePasswordPolicy(EndpointAuthHelper& endpointAuthHelper);

// The 400 for a password that doesn't meet a rule: the sentence, the body's
// `field` that had the password, and the rule's code as `constraint`.
crow::response PasswordRefused(
    const Auth::PasswordProblem& problem, std::string_view field);

}  // namespace Endpoints
