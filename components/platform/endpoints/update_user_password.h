#pragma once

#include <crow.h>

#include "util/json_value.h"

class EndpointAuthHelper;

namespace Endpoints {

// Uses the logged-in user (session) like set_user_info.
// The JSON body must contain: old_password, new_password.
//
// 401 (type invalid_credentials) when old_password is wrong. After as many
// wrong ones as sign-in allows, 429 (type too_many_attempts) without looking at
// the password, until sign-in's window has passed
// (Auth::PersonHelper::CheckCurrentPassword). They are counted apart from wrong
// sign-ins, so they can't lock the account's owner out of signing in elsewhere.
//
// A new password that doesn't meet the rules (Auth::PasswordPolicy) is a 400 with
// `field` "new_password" and the rule's code as `constraint`, answered only once
// old_password is found right.
void UpdateUserPassword(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp,
    const Json::Value& message);

} // namespace Endpoints