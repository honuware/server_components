#pragma once

#include <crow.h>

#include "endpoints/endpoint_auth_helper.h"
#include "util/json_value.h"

namespace Endpoints {

// VAMP Phase 22.5. The routes of signing in with Google or Microsoft:
//
//   GET  /api/external_sign_in/providers  what this site has turned on
//   GET  /api/external_sign_in/bind       (the studio) ties the sign-in to this browser
//   GET  /api/external_sign_in/start      (shared address) off to the provider
//   GET  /api/external_sign_in/return     (shared address) back from it
//   POST /api/external_sign_in/finish     (the studio) its code for a session
//
// See Auth::ExternalSignInHelper for the first two steps and
// Auth::ExternalLoginLinker for the last.

// `{"providers":["google","microsoft"]}`: the studio's own choice, for the
// Sign In and Register pages to show the buttons. Public.
void GetExternalSignInProviders(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp);

// `{"binding":"..."}`, and the browser binding cookie on this (the studio's)
// address: HttpOnly, so the page never sees the value, only its hash, which it
// sends to start as `binding=`. A browser that already has a good one keeps it
// (two tabs can sign in at once). The code the sign-in ends with works only in
// a browser with this cookie. Public.
void BindExternalSignInBrowser(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp);

// `?provider=google&site=<the studio's site key>&binding=<from bind>`: a 302
// to the provider's sign-in page, with the signed state cookie. A 400 when it
// can't (the site doesn't exist or hasn't turned the provider on, there is no
// binding, or the platform isn't set up): never says which.
void StartExternalSignIn(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp);

// The provider's redirect back: a 302 to the studio's site with `?code=` (or
// `?error=`), or a 400 when the studio can't be known.
void ReturnFromExternalSignIn(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp);

// Body `{"code": "...", "remember"?: bool, "password"?: "...",
// "first_name"?: "...", "last_name"?: "..."}`. The answer's `status` is one of
//   signed_in         200, the session cookies set; `new_account` says whether
//                     this sign-in made the account
//   password_required 200, with `email` and `provider`: an account has this
//                     address and its password is wanted (send the code again
//                     with `password`)
//   name_required     200, with `email`, `provider`, `first_name`, `last_name`
//                     (what the provider gave): send the code again with names
//   verify_email      200: an account was made and a verification email sent
// A wrong password or an account that may not sign in is 401; a code that is
// unknown, used, late, for another site, or from a browser without the binding
// cookie its sign-in started with, is 400; too many tries from one address, 429.
void FinishExternalSignIn(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp,
    const Json::Value& message);

}  // namespace Endpoints
