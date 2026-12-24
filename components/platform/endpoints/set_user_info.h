#pragma once

#include <crow.h>

#include "util/json_value.h"

class EndpointAuthHelper;

namespace Endpoints {

// Uses the logged-in user (session) like get_user_info.
// The JSON body may contain any of: email, first_name, last_name, and
// current_password. Missing fields are not an error.
//
// Security finding S3: a NEW email is not written. It needs current_password
// (401 when wrong or missing), and a confirmation link is mailed to the new
// address; people.email changes only when /api/confirm_email_change follows
// it. The account's own address is no change. A refused change (401, or 400
// for an unusable address, one another account has, or an account with no
// password) changes nothing.
//
// Two limits answer 429 (type too_many_attempts), and also change nothing: the
// limit on wrong current passwords, before the password is looked at
// (Auth::PersonHelper::CheckCurrentPassword: shared with
// /api/update_user_password, and apart from the sign-in limit); and the caps on confirmation mails per new address and
// per account (Auth::LoginGate::CheckBeforeEmailChangeMail). Only a new email
// is ever counted or limited.
//
// 200 answers {"email_change": "pending"} when a
// link was mailed, {"email_change": "none"} otherwise.
void SetUserInfo(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp,
    const Json::Value& message);

} // namespace Endpoints