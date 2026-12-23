#pragma once

#include <crow.h>

#include "endpoints/endpoint_auth_helper.h"
#include "util/json_value.h"

namespace Endpoints {

// POST /api/confirm_email_change with JSON body
//   { "email": "...", "new_email": "...", "secret": "..." }
// Security finding S3. The confirmation mail's link opens the SPA, which posts
// its three values here; no session is needed (the link may be opened on
// another device), as the secret is the credential. 200 answers
// {"email": "<the new address>"} once people.email has changed and the old
// address has been told; otherwise ONE generic 400, "email change link is
// invalid or expired", whatever was wrong with the link, or a 400 saying the
// address was taken meanwhile.
void ConfirmEmailChange(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp,
    const Json::Value& message);

}  // namespace Endpoints
