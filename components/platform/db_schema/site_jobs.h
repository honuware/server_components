#pragma once

#include <string>
#include <string_view>

#include "sql_util/schema/database_info.h"

namespace DbSchema {

// What the setup worker has to do, is doing and has done to clients' sites. Like
// `tenants`, both tables live ONLY in the control database.
//
// Neither ever holds a password, a key or a token: `request` and `detail` are
// shown to people, and the table is kept.
inline constexpr std::string_view kSiteJobsTable = "site_jobs";
inline constexpr std::string_view kSiteJobsId = "id";
inline constexpr std::string_view kSiteJobsKind = "kind";
// The site, by key: a `create_site` job has it long before there's a tenant.
inline constexpr std::string_view kSiteJobsSiteKey = "site_key";
inline constexpr std::string_view kSiteJobsTenantId = "tenant_id";  // null until the site exists
inline constexpr std::string_view kSiteJobsDomainId = "domain_id";  // nullable
inline constexpr std::string_view kSiteJobsRequest = "request";     // JSON, as it was asked for
// JSON: what the steps have found and made, for the steps after them and for the
// console (the DNS records to add, the name servers).
inline constexpr std::string_view kSiteJobsProgress = "progress";
inline constexpr std::string_view kSiteJobsStep = "step";
inline constexpr std::string_view kSiteJobsStatus = "status";
// What a person needs to know, or do.
inline constexpr std::string_view kSiteJobsDetail = "detail";
inline constexpr std::string_view kSiteJobsAttempts = "attempts";  // failures of this step
// Null: only a person moves it on.
inline constexpr std::string_view kSiteJobsNextRunUs = "next_run_us";
inline constexpr std::string_view kSiteJobsLeaseUntilUs = "lease_until_us";
inline constexpr std::string_view kSiteJobsRequestedBy = "requested_by";
// Who said the copied DNS records are right, and when; null until then.
inline constexpr std::string_view kSiteJobsConfirmedBy = "confirmed_by";
inline constexpr std::string_view kSiteJobsConfirmedUs = "confirmed_us";
inline constexpr std::string_view kSiteJobsCreatedUs = "created_us";
inline constexpr std::string_view kSiteJobsUpdatedUs = "updated_us";

inline constexpr std::string_view kSiteJobCreateSite = "create_site";
inline constexpr std::string_view kSiteJobAddDomain = "add_domain";
inline constexpr std::string_view kSiteJobRemoveDomain = "remove_domain";
inline constexpr std::string_view kSiteJobSuspendSite = "suspend_site";
inline constexpr std::string_view kSiteJobResumeSite = "resume_site";

inline constexpr std::string_view kSiteJobQueued = "queued";
inline constexpr std::string_view kSiteJobRunning = "running";
inline constexpr std::string_view kSiteJobWaiting = "waiting";
inline constexpr std::string_view kSiteJobDone = "done";
inline constexpr std::string_view kSiteJobFailed = "failed";
inline constexpr std::string_view kSiteJobCancelled = "cancelled";

inline constexpr std::string_view kSiteJobsKindCheck = "site_jobs_kind_check";
inline constexpr std::string_view kSiteJobsStatusCheck = "site_jobs_status_check";

// One row per step finished, retried or failed.
inline constexpr std::string_view kSiteJobEventsTable = "site_job_events";
inline constexpr std::string_view kSiteJobEventsId = "id";
inline constexpr std::string_view kSiteJobEventsJobId = "job_id";
inline constexpr std::string_view kSiteJobEventsStep = "step";
inline constexpr std::string_view kSiteJobEventsOutcome = "outcome";
inline constexpr std::string_view kSiteJobEventsMessage = "message";
inline constexpr std::string_view kSiteJobEventsCreatedUs = "created_us";

inline constexpr std::string_view kSiteJobEventDone = "done";
inline constexpr std::string_view kSiteJobEventRetrying = "retrying";
inline constexpr std::string_view kSiteJobEventFailed = "failed";
// What a person did: asked, confirmed, retried, cancelled.
inline constexpr std::string_view kSiteJobEventPerson = "person";

void MakeSiteJobsTable(DatabaseInfo databaseInfo);
void MakeSiteJobEventsTable(DatabaseInfo databaseInfo);

}  // namespace DbSchema
