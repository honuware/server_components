#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "business_logic/assistant/assistant_retention.h"
#include "sql_util/database_access/transaction.h"
#include "util/secrets/secrets_helper.h"

namespace Assistant {

// Helpdesk Phase 12: a signed-out visitor is a cookie, not a person. It holds a
// random key and this site's signature on it, and says nothing about them.
// They get it by pressing Got it on the notice, never before.
inline constexpr std::string_view kVisitorCookieName = "assistant_visitor";
inline constexpr int64_t kVisitorCookieLifetimeUs =
    kVisitorKeptDays * 24 * 3'600 * 1'000'000LL;

// The site's own key for the two functions below, made the first time it's
// needed. Another site's cookie means nothing here.
std::string LoadVisitorSigningKey(Transaction& transaction, Secrets::SecretsHelper& secrets);

std::string NewVisitorKey();

std::string MakeVisitorCookie(std::string_view signingKey, std::string_view visitorKey);

// The visitor key in a cookie, or std::nullopt for one this site didn't sign.
std::optional<std::string> ReadVisitorCookie(
    std::string_view signingKey, std::string_view cookie);

// What a network address is stored and counted as: scrambled, so the table never
// says who visited. An IPv6 address counts as its /64, all of which belongs to
// one network; any other text (none, in a test) as itself.
std::string VisitorAddressKey(std::string_view signingKey, std::string_view address);

}  // namespace Assistant
