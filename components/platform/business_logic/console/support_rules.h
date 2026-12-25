#pragma once

#include <cstdint>
#include <stdexcept>
#include <string_view>

#include "sql_util/database_access/database_helper.h"
#include "util/json_value.h"
#include "util/secrets/secrets_helper.h"

namespace Console {

// What a support session may not do on a client's site, though it has
// administrator rights: change passwords (or the address one is reset through),
// roles, or payment keys, or the record of its own visits.
// EndpointAuthHelper applies these; an app's own routes that change any of them
// call EndpointAuthHelper::RequireNotSupport first.

// Said to whoever tries, and the code that goes with it.
inline constexpr std::string_view kSupportCannotChange = "Platform support can't change this.";
inline constexpr const char* kSupportCannotChangeCode = "support_cannot_change";

// Whether the generic table routes must refuse a support session's write to the
// table. `rowValues` is the row sent, or null: on `people` only the names may
// change, and no row may be added or removed.
bool SupportMayWrite(std::string_view tableName, bool isUpdate, const Json::Value* rowValues);

// Whether a site's setting is one of its payment settings: the processor, its
// mode, and every key.
bool IsPaymentKeySetting(std::string_view name);

// Thrown by the settings below. The write's transaction rolls back.
class SupportCannotChange : public std::runtime_error {
public:
    SupportCannotChange() : std::runtime_error(std::string(kSupportCannotChange)) {}
};

// The site's settings for a signed-in person: the same as `inner`, but throwing
// SupportCannotChange when that person is the support person and saves a payment
// setting. So no route can forget to refuse it.
Secrets::SecretsHelperPtr GuardPaymentKeys(
    Secrets::SecretsHelperPtr inner, DatabaseHelper databaseHelper, int64_t personId);

}  // namespace Console
