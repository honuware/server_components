#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "business_logic/tenancy/control_database.h"
#include "util/env.h"

namespace Console {

// How an operator opens a client's site as "Platform support":
//   1. on the platform's site, CreateSupportLink checks the site and the reason
//      and gives an address on the client's own domain with a one-time token;
//   2. the client's page posts the token, and UseSupportToken takes it, once;
//   3. OpenSupportSession makes the session in the client's own database.
// What the operator did is written in the control database before the session
// exists, and in the client's auth_events with it.
//
// It goes one way. Nothing here reads anything a client's database says about who
// someone is, and nothing a client's site sends reaches the platform's own.

// For how long a support session lasts: whole minutes from 1 to 480. Anything
// else, or unset, is 60.
inline constexpr const char* kSupportMinutesEnvVar = "HONUWARE_SUPPORT_MINUTES";
inline constexpr std::chrono::minutes kDefaultSupportTime{60};
std::chrono::minutes ReadSupportTime(
    const Util::EnvironmentReader& environment = Util::ProcessEnvironment());

inline constexpr std::chrono::seconds kSupportTokenTime{60};
inline constexpr size_t kShortestSupportReason = 10;   // characters
inline constexpr size_t kLongestSupportReason = 500;

// The page of the app that takes the token from the address's fragment, which
// browsers send to no server, and posts it to /api/support/sign_in.
inline constexpr std::string_view kSupportPagePath = "/platform-support";

struct SupportOperator {
    int64_t personId = 0;   // on the platform's own site
    std::string name;
};

struct SupportLink {
    enum class Problem {
        None,
        BadReason,      // not 10 to 500 characters
        UnknownSite,    // no such site, or it isn't active
        PlatformSite,   // the platform's own: sign in there
        NoAddress,      // it has no active primary domain
    };
    Problem problem = Problem::None;
    std::string url;
    int64_t expiresUs = 0;
};

// The start of the address is "https://<domain>", or "http://<domain>:<port>" when
// `developmentPort` is given (a developer's machine or a walkthrough, never
// production; empty means no port).
SupportLink CreateSupportLink(const Tenancy::ControlAccess& control,
    std::string_view platformSiteKey, std::string_view siteKey, std::string_view reason,
    const SupportOperator& supportOperator,
    const std::optional<std::string>& developmentPort = std::nullopt);

struct SupportVisit {
    enum class Problem {
        None,
        Unknown,   // no such token, or it was made for another site
        Used,
        Expired,
    };
    Problem problem = Problem::Unknown;
    std::string sessionToken;   // the session to make in the site's database
    int64_t lifetimeUs = 0;
    int64_t untilUs = 0;
    std::string operatorName;
    std::string reason;
};

// Takes a token presented to the site `tenantId`, and writes that the visit
// started. A token presented anywhere is used up, whatever the answer.
SupportVisit UseSupportToken(const Tenancy::ControlAccess& control, int64_t tenantId,
    std::string_view token, std::chrono::minutes lasts = ReadSupportTime());

// In the client site's own transaction: makes sure of its support person, their
// administrator role and the session, and writes auth_events. Throws when the site
// has no administrator role.
void OpenSupportSession(Transaction& transaction, DatabaseHelper databaseHelper,
    const SupportVisit& visit, std::string_view ip, std::string_view userAgent);

// Writes that a visit ended, for a support session of the site `tenantId` that was
// signed out of. Any other session is nothing to it.
void RecordSupportEnded(const Tenancy::ControlAccess& control, int64_t tenantId,
    std::string_view sessionToken);

}  // namespace Console
