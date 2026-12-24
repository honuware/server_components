#pragma once

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"
#include "util/secrets/secrets_helper.h"

namespace Live {

// Whether a site's visitors may watch and join its live sessions at all, before any
// session's own rule is asked (endpoints/live_sessions.h and
// endpoints/live_participation.h say which routes ask).
//
// A seam, because only the app knows: a studio can hide its live page with a setting
// of the app's, for example, and a hidden page's routes shouldn't go on answering.
// An app registers its own with webApp.SetService<Live::WatchRoutesGate>(...);
// without one the routes are open. Video::WatchRoutesGate is a different question,
// about the videos page: an app that hides both registers both.
class WatchRoutesGate {
public:
    virtual ~WatchRoutesGate() = default;

    // Asked on every such request, inside its transaction, so a changed setting
    // counts at once. `secrets` reads the site's own config_secrets. Closed is
    // closed to everyone, managers too; running the sessions never asks. If this
    // throws, the request answers 500 and shows no session.
    virtual bool IsOpen(
        Transaction& transaction, DatabaseHelper databaseHelper,
        Secrets::SecretsHelperPtr secrets) const = 0;
};

}  // namespace Live
