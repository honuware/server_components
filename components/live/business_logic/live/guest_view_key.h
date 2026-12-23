#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"

namespace Live {

// login_attempts.kind for a guest-view key this server never made.
inline constexpr std::string_view kGuestViewKeyAttemptKind = "live_guest_view_key";

// Keys that let a page without a sign-in show one guest: a browser source in the
// host's recording program. A key is for one participant and for watching only, and
// it works while that guest is invited or on stage in a session that isn't over.
class GuestViewKeys {
public:
    // Unknown keys from one address in 15 minutes before the rest are refused.
    static constexpr int64_t kMaxUnknownPerIp = 30;

    explicit GuestViewKeys(DatabaseHelper databaseHelper);

    // Makes a key, and stops the guest's older ones. The key is returned this once
    // and stored only as a hash: never log it. Empty when there's no such guest with
    // the host now.
    std::optional<std::string> Create(
        Transaction& transaction, int64_t participantId, int64_t createdByPersonId);

    struct Lookup {
        // The guest it opens, when it works now.
        std::optional<int64_t> participantId;
        // Whether this server ever made it. One that has stopped working is no
        // guess: the page goes on asking after its guest has left.
        bool isKnown = false;
    };
    Lookup Find(Transaction& transaction, std::string_view key) const;

    // For keys that aren't known, by address ("" is always allowed).
    bool AllowsUnknownFrom(Transaction& transaction, std::string_view ip) const;
    void RecordUnknown(Transaction& transaction, std::string_view ip) const;

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace Live
