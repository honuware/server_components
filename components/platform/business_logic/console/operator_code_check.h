#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "business_logic/tenancy/control_database.h"
#include "util/env.h"

namespace Console {

// For how long a right code opens the console: whole hours from 1 to 168.
// Anything else, or unset, is 12.
inline constexpr const char* kConsoleCodeHoursEnvVar = "HONUWARE_CONSOLE_CODE_HOURS";
inline constexpr std::chrono::hours kDefaultConsoleCodeTime{12};
std::chrono::hours ReadConsoleCodeTime(
    const Util::EnvironmentReader& environment = Util::ProcessEnvironment());

inline constexpr int64_t kWrongCodesBeforeLock = 5;
inline constexpr std::chrono::minutes kLockTime{15};
inline constexpr int kRecoveryCodeCount = 10;

// The code a platform administrator types before the console opens: from an
// authenticator app, or one of ten recovery codes that each work once.
//
// `personId` is the person's id on the platform's own site and `sessionToken`
// their session's token there. Whoever calls this has checked both, and that the
// person is an administrator: Endpoints::RequireConsoleOperator is the one gate.
//
// Every method runs its own transaction on the control database. Call them with no
// other one open.
class OperatorCodeCheck {
public:
    explicit OperatorCodeCheck(
        Tenancy::ControlAccess control, std::chrono::hours openFor = ReadConsoleCodeTime());

    struct Status {
        bool setUp = false;   // they've proved an authenticator works
        int recoveryCodesLeft = 0;
        std::optional<int64_t> lockedUntilUs;
        std::optional<int64_t> openUntilUs;   // for this session
    };
    Status GetStatus(int64_t personId, std::string_view sessionToken) const;

    struct Setup {
        std::string key;       // base32, to type into the app
        std::string address;   // otpauth://, for a QR code
    };
    // A new key to confirm, in place of one never confirmed. std::nullopt when the
    // person has a confirmed one: nobody replaces that from the web.
    std::optional<Setup> Start(
        int64_t personId, std::string_view account, std::string_view issuer);

    enum class Outcome { Right, Wrong, Locked, NotSetUp, AlreadySetUp };
    struct Answer {
        Outcome outcome = Outcome::Wrong;
        std::optional<int64_t> lockedUntilUs;     // when Locked
        int64_t openUntilUs = 0;                  // when Right
        std::vector<std::string> recoveryCodes;   // when Confirm is Right: shown once
    };
    // The first code of a new key. Right, it sets the person up, gives them their
    // recovery codes and opens the console for this session.
    Answer Confirm(int64_t personId, std::string_view sessionToken, std::string_view code);
    // A code from the app, or a recovery code, which is then used up. Right, it
    // opens the console for this session.
    Answer Check(int64_t personId, std::string_view sessionToken, std::string_view code);

    // Ten new recovery codes in place of the old ones; std::nullopt when the person
    // isn't set up. For someone whose console is open.
    std::optional<std::vector<std::string>> NewRecoveryCodes(int64_t personId);

    // Whether the console is open for this person's session.
    bool IsOpen(int64_t personId, std::string_view sessionToken) const;

    // Forgets the person's code, so that they set one up again, and closes the
    // console for them. Whether they had one. Never from the web: see
    // RunResetOperatorCode.
    bool Reset(int64_t personId);

private:
    Answer Try(int64_t personId, std::string_view sessionToken, std::string_view code,
        bool confirming);

    Tenancy::ControlAccess control_;
    std::chrono::hours openFor_;
};

// The command line of the server's database helper, for an operator who has lost
// their authenticator and their recovery codes:
//   --reset_operator_code=<their email address on the platform's site>
inline constexpr std::string_view kResetOperatorCodeFlag = "reset_operator_code";

struct ResetOperatorCodeResult {
    bool ok = false;
    std::string message;   // for the console it was run from
};
// What that flag runs: finds the person on the platform's own site and resets
// them. Nothing changes unless `ok`.
ResetOperatorCodeResult RunResetOperatorCode(
    Tenancy::ControlAccess control, TransactionProviderPtr platformSite,
    DatabaseHelper platformSiteDatabase, std::string_view email);

}  // namespace Console
