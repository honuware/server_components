#pragma once

#include <optional>
#include <string_view>

#include <crow.h>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"
#include "sql_util/database_access/transaction_provider.h"
#include "util/json_value.h"
#include "util/mail/mail_helper.h"
#include "util/secrets/secrets_helper.h"

class EndpointAuthHelper;
class WebApp;

namespace Endpoints {

// H13 — what every scheduled-job endpoint shares, the framework's and an
// app's alike. The scheduler POSTs an empty body to /api/admin/<job> as the
// scheduler service account; an administrator can do the same by hand. Each
// job checks run_scheduled_jobs before anything else, runs in one
// transaction, and answers 200 with its counts. A job decides for itself
// whether there is work, so calling it again is safe.

using ScheduledJobPost = Json::Value (*)(EndpointAuthHelper&, const crow::request&, crow::response&);

// Runs the named job in the caller's transaction and returns its counts, or
// nullopt for a name it doesn't know. PlatformJobs::RunPlatformJob is the
// framework's; an app passes its own for its own jobs.
using ScheduledJobRunner = std::optional<Json::Value> (*)(
    Transaction&, DatabaseHelper, Secrets::SecretsHelper&, const ::Mail::MailHelperPtr&, std::string_view);

// The route handler every job TU registers: runs `post`, writes its JSON on a
// 200 (and logs it: the scheduler's own log has only the status), and turns
// an exception into a 500 (the transaction rolls back).
void HandleScheduledJobPost(WebApp* webApp, const crow::request& req, crow::response& resp,
                            ScheduledJobPost post);

// The body of every job endpoint: 401 signed out, 403 without
// run_scheduled_jobs, 500 without a database or for a name `runner` doesn't
// know; otherwise runs the job in one transaction, sets resp.code = 200 and
// returns its counts.
Json::Value PostScheduledJob(EndpointAuthHelper& endpointAuthHelper, crow::response& resp,
                             std::string_view jobName, ScheduledJobRunner runner);

// H14 (CommunityFinder EV6, its OQ10) -- for a job that must not run inside one
// transaction: one that waits on the network, such as a feed import. The
// runner gets the transaction provider instead of an open transaction, and
// opens its own short transactions around the parts that touch the database.
// Returns the counts, or nullopt for a name it doesn't know.
using ScheduledJobDatabaseRunner = std::optional<Json::Value> (*)(
    TransactionProvider&, DatabaseHelper, Secrets::SecretsHelper&, const ::Mail::MailHelperPtr&,
    std::string_view);

// PostScheduledJob's twin for such a job. The same 401/403 gate, checked in a
// short transaction of its own that has closed before the runner starts, and
// the same answers (500 without a database, for an unknown name, or for an
// exception, through HandleScheduledJobPost, which also logs the counts).
// What the runner already committed stays committed when it later fails.
Json::Value PostScheduledJobWithDatabase(EndpointAuthHelper& endpointAuthHelper,
                                         crow::response& resp, std::string_view jobName,
                                         ScheduledJobDatabaseRunner runner);

// The same, on a given provider rather than the request's own. The one above
// calls this with endpointAuthHelper.GetTransactionProvider(); a test passes a
// provider that can see when transactions open and close.
Json::Value PostScheduledJobWithDatabase(EndpointAuthHelper& endpointAuthHelper,
                                         TransactionProvider& transactionProvider,
                                         crow::response& resp, std::string_view jobName,
                                         ScheduledJobDatabaseRunner runner);

}  // namespace Endpoints
