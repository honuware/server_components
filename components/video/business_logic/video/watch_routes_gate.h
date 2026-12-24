#pragma once

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"
#include "util/secrets/secrets_helper.h"

namespace Video {

// Whether a site's visitors may use the watch routes (endpoints/watch_videos.h)
// at all, before any video's own rule is asked.
//
// A seam, because only the app knows: a studio can hide its videos page with a
// setting of the app's, for example, and a hidden page's routes shouldn't go on
// answering. An app registers its own with
// webApp.SetService<Video::WatchRoutesGate>(...); without one the routes are open.
class WatchRoutesGate {
public:
    virtual ~WatchRoutesGate() = default;

    // Asked on every watch request, inside its transaction, so a changed setting
    // counts at once. `secrets` reads the site's own config_secrets. Closed is
    // closed to everyone, managers too; managing videos never asks. If this
    // throws, the request answers 500 and shows no video.
    virtual bool IsOpen(
        Transaction& transaction, DatabaseHelper databaseHelper,
        Secrets::SecretsHelperPtr secrets) const = 0;
};

}  // namespace Video
