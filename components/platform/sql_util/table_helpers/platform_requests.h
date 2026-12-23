#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

struct NewPlatformRequest {
    std::string siteKey;
    std::string studioName;
    std::string senderName;
    std::string senderRole;  // a kPlatformRequestsSenderRole* constant
    std::string senderEmail;
    std::string kind;        // a kPlatformRequestsKind* constant
    std::string words;
    std::string page;
};

// Helpdesk Phase 10: what studios asked the platform team
// (db_schema/platform_requests.h). `transaction` is always one on the platform
// site's own database.
class PlatformRequests {
public:
    explicit PlatformRequests(DatabaseHelper databaseHelper);
    PlatformRequests(const PlatformRequests&) = default;
    PlatformRequests& operator=(const PlatformRequests&) = default;
    ~PlatformRequests() = default;

    // Adds it as new. Returns its id.
    int64_t AddRequest(Transaction& transaction, const NewPlatformRequest& request);

    KeyValueTable GetRequest(Transaction& transaction, int64_t id) const;

    // Newest first, at most `limit`, starting after the one with id `beforeId`
    // (0: from the newest).
    KeyValueTableArray GetRequests(Transaction& transaction, int64_t beforeId, int64_t limit) const;

    // The same, but only one studio's.
    KeyValueTableArray GetRequestsFrom(
        Transaction& transaction, std::string_view siteKey, int64_t beforeId, int64_t limit) const;

    // Moves a new request of this kind to `status`, with `answer` (empty: none),
    // and returns its row. Empty, changing nothing, when it isn't new, isn't of
    // that kind or isn't there: so of two answers at once only one counts.
    KeyValueTable Answer(
        Transaction& transaction, int64_t id, std::string_view kind, std::string_view status,
        std::string_view answer);

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
