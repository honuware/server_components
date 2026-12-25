#pragma once

#include <crow.h>

class EndpointAuthHelper;

// The code that opens the platform's console. All on the platform's own site, for
// its administrators: RequirePlatformAdministrator's 401, 403 and 503 otherwise
// (endpoints/console_operator.h). Times are microseconds since 1970, or null.
//
// Nothing here replaces an authenticator that was set up: an operator who has lost
// it and their recovery codes is reset on the server
// (Console::kResetOperatorCodeFlag).
namespace Endpoints {

// GET /api/platform/console: {"set_up", "open", "open_until_us", "locked_until_us",
// "recovery_codes_left"}, for this person and session.
void GetConsoleStatus(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp);

// POST /api/platform/console/start {}: a new key to set an authenticator up with,
// {"key", "address"}: the key to type, and the otpauth:// address of a QR code.
// 409 "console_code_set_up" for someone who has one.
void PostConsoleStart(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp);

// POST /api/platform/console/confirm {"code"}: the new authenticator's first code.
// Opens the console: {"open_until_us", "recovery_codes"}, ten that are never shown
// again.
// POST /api/platform/console/check {"code"}: a code, or a recovery code, which is
// then used up. Opens the console: {"open_until_us"}.
//
// Both:
//   400  "console_code_wrong": wrong, used already, or not a code at all;
//   409  "console_code_not_set_up", or "console_code_set_up" to confirm;
//   429  "console_code_locked", with "locked_until_us": five wrong in a row.
void PostConsoleConfirm(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp);
void PostConsoleCheck(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp);

// POST /api/platform/console/recovery_codes {}: ten new ones in place of the old,
// {"recovery_codes"}. The console must be open (RequireConsoleOperator).
void PostConsoleRecoveryCodes(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp);

}  // namespace Endpoints
