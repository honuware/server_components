#pragma once

#include <crow.h>

#include "endpoints/endpoint_auth_helper.h"

namespace Endpoints {

// VAMP Phase 22.7: the routes of the stand-in Google and Microsoft
// (Auth::StandInIdentityProvider), for the walkthrough and for tests. Every
// one answers 404 unless the server registered a stand-in, and a production
// server never does (ServerConfig::ValidateProdEnvironment refuses to start
// with HONUWARE_STAND_IN_SIGN_IN set).
//
//   GET  /api/stand_in_idp/<provider>/authorize  a small sign-in page
//   GET  /api/stand_in_idp/<provider>/complete   the page's submit: a 302 back
//                                                to the return address with a code
//   POST /api/stand_in_idp/<provider>/token      the code-for-token swap
//   GET  /api/stand_in_idp/keys                  the key set
void GetStandInKeys(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp);

}  // namespace Endpoints
