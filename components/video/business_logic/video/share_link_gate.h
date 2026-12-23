#pragma once

#include <cstdint>
#include <string_view>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"
#include "util/secrets/secrets_helper.h"

namespace Video {

// login_attempts.kind for a share link that didn't open a video.
inline constexpr std::string_view kShareLinkAttemptKind = "video_share_link";

// Settings a site can change; without them the defaults below hold.
inline constexpr std::string_view kShareLinkMaxFailuresPerIpSetting =
    "video_share_link_max_failures_per_ip_per_window";
inline constexpr std::string_view kShareLinkFailureWindowSetting =
    "video_share_link_failure_window_in_micros";

// Slows down someone trying tokens, the way Auth::LoginGate does for sign-in:
// too many failures from one address and it is refused for a while, before any
// token is looked up. Only failures count, so a link shared with a whole class
// on one studio's network keeps opening.
class ShareLinkGate {
public:
    static constexpr int64_t kDefaultMaxFailuresPerIp = 30;
    static constexpr int64_t kDefaultFailureWindowUs = 15LL * 60LL * 1000000LL;

    explicit ShareLinkGate(DatabaseHelper databaseHelper);

    // An address the server couldn't work out ("") is let through, as the sign-in
    // gate does: refusing it would refuse everyone behind the same fault.
    bool Allows(
        Transaction& transaction, Secrets::SecretsHelperPtr secrets, std::string_view ip) const;

    void RecordFailure(Transaction& transaction, std::string_view ip) const;

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace Video
