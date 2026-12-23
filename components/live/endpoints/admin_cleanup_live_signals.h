#pragma once

// The live component's scheduled job, beside the framework's
// (endpoints/scheduled_job_handler.h): an app that runs live sessions has its scheduler
// call it every minute.
//   POST /api/admin/cleanup_live_signals -> {"live_signals_deleted": n}
//     Deletes the mailbox's messages before they are 10 minutes old, whether or not
//     anybody uses the mailbox again: they hold guests' network addresses. Gated on
//     run_scheduled_jobs; the body is ignored, and calling it again is safe.
namespace Endpoints {

void RegisterLiveCleanupRoute();

}  // namespace Endpoints
