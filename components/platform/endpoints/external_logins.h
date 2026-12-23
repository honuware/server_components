#pragma once

#include <crow.h>

#include "endpoints/endpoint_auth_helper.h"
#include "util/json_value.h"

namespace Endpoints {

// VAMP Phase 22.5: My Account's "Sign-in methods", for a signed-in person.

// GET /api/external_logins:
//   {"has_password": bool,
//    "links": [{"id", "provider", "email", "linked_us", "last_used_us"}, ...]}
// The person's own links only. 401 when not signed in.
void GetExternalLogins(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp);

// POST /api/external_logins/remove with `{"id": <link id>}`. 200 when removed;
// 404 when the person has no such link; 400 when it is their last way in
// (no password and no other link), with nothing removed. Someone who has no
// password sets one through Forgot password.
// A body that is not JSON, or has no whole-number id, is a 400 too. 401 when not
// signed in, whatever the body.
void RemoveExternalLogin(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp,
    const Json::Value& message);

}  // namespace Endpoints
