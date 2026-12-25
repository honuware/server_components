#pragma once

#include <cstdint>
#include <string>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"
#include "util/secrets/secrets_helper.h"

namespace Video {

// What the library needs to know of the site it's on.
struct VideoLibrarySettings {
    // The IANA name of the zone the Date filter's years, months and days are in.
    std::string timeZone = "UTC";
    // How long a video is among the New Videos: added in the last this many days.
    int64_t newVideoDays = 5;
    // Searching what is said in the videos (TranscriptSearch, which holds each of
    // these to a sensible range): the lines one search gives, 1 to 100; the
    // characters it may have, 1 to 500; and the days that a search which found
    // nothing stays counted, 1 to 3650.
    int64_t transcriptSearchMaxResults = 20;
    int64_t transcriptSearchMaxLength = 100;
    int64_t searchTotalsKeepDays = 90;
};

// A seam, as WatchRoutesGate is: the app knows the studio's time zone, how long
// it calls a video new and what it lets a search do. An app registers its own with
// webApp.SetService<Video::VideoLibrarySettingsSource>(...); without one the
// library uses the defaults above.
class VideoLibrarySettingsSource {
public:
    virtual ~VideoLibrarySettingsSource() = default;

    // Asked on every library request, inside its transaction.
    virtual VideoLibrarySettings Read(
        Transaction& transaction, DatabaseHelper databaseHelper,
        Secrets::SecretsHelperPtr secrets) const = 0;
};

}  // namespace Video
