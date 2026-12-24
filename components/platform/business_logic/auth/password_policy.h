#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "business_logic/auth/leaked_password_checker.h"
#include "business_logic/auth/person.h"
#include "sql_util/database_access/transaction.h"
#include "util/secrets/secrets_helper.h"

namespace Auth {

// The studio's choices, from its settings.
struct PasswordRules {
    static constexpr std::int64_t kMaxLength = 128;

    std::int64_t minLength = 15;
    bool checkLeaked = true;
    bool requireMix = false;
};

// Reads the three auth_password_* settings. One that is missing, or isn't a value
// it can have (a length from 1 to kMaxLength, "true" or "false"), reads as its
// default above.
PasswordRules LoadPasswordRules(
    Transaction& transaction, const Secrets::SecretsHelperPtr& secrets);

// What PasswordProblem::code can be.
inline constexpr std::string_view kPasswordTooShort = "too_short";
inline constexpr std::string_view kPasswordTooLong = "too_long";
inline constexpr std::string_view kPasswordCommon = "common";
inline constexpr std::string_view kPasswordContainsName = "contains_name";
inline constexpr std::string_view kPasswordNeedsMix = "needs_mix";
inline constexpr std::string_view kPasswordLeaked = "leaked";

// The first rule a password doesn't meet.
struct PasswordProblem {
    std::string code;
    // For the person choosing the password.
    std::string sentence;
};

// The rules for a password somebody CHOOSES: at sign-up, from a reset link, and
// when changing it. Never for signing in, or for a password the server or a seed
// makes: passwords older than the rules keep working.
//
// Lengths are in characters (Unicode code points), not bytes. Nothing is trimmed
// or cut off, and any character is allowed.
class PasswordPolicy {
public:
    // Without a `leakedPasswordChecker` the leaked rule is skipped, so that the
    // others can be checked inside a transaction.
    explicit PasswordPolicy(
        PasswordRules rules, LeakedPasswordCheckerPtr leakedPasswordChecker = nullptr);

    // The first rule not met, or nothing. `person` is whose password it will be:
    // leave a name empty when it isn't known, or mustn't be given away.
    //
    // Last, and only if every other rule is met, it asks the leaked-password
    // checker, which can wait on the network: have no transaction open.
    std::optional<PasswordProblem> Check(
        std::string_view password, const PersonInfo& person) const;

    // Only the rule against the person's own name and email address.
    static std::optional<PasswordProblem> CheckName(
        std::string_view password, const PersonInfo& person);

private:
    PasswordRules rules_;
    LeakedPasswordCheckerPtr leakedPasswordChecker_;
};

}  // namespace Auth
