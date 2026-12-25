#include "site_jobs.h"

#include <stdexcept>
#include <utility>

#include "sql_util/database_access/database_crud_helpers.h"
#include "util/types.h"

namespace TableHelpers {
namespace {

std::string Name(std::string_view column) { return std::string(column); }

std::string TextOf(const std::optional<int64_t>& number) {
    return number ? StringFromInt(*number) : std::string();
}

std::optional<int64_t> NumberOf(const std::string& text) {
    return text.empty() ? std::nullopt : std::optional<int64_t>(std::stoll(text));
}

SiteJobRow RowFromKeyValueTable(const KeyValueTable& row) {
    const auto text = [&](std::string_view column) { return row.at(Name(column)); };
    SiteJobRow result;
    result.id = std::stoll(text(DbSchema::kSiteJobsId));
    result.kind = text(DbSchema::kSiteJobsKind);
    result.siteKey = text(DbSchema::kSiteJobsSiteKey);
    result.tenantId = NumberOf(text(DbSchema::kSiteJobsTenantId));
    result.domainId = NumberOf(text(DbSchema::kSiteJobsDomainId));
    result.request = Json::Value::FromText(text(DbSchema::kSiteJobsRequest));
    result.progress = Json::Value::FromText(text(DbSchema::kSiteJobsProgress));
    result.step = text(DbSchema::kSiteJobsStep);
    result.status = text(DbSchema::kSiteJobsStatus);
    result.detail = text(DbSchema::kSiteJobsDetail);
    result.attempts = std::stoll(text(DbSchema::kSiteJobsAttempts));
    result.nextRunUs = NumberOf(text(DbSchema::kSiteJobsNextRunUs));
    result.leaseUntilUs = std::stoll(text(DbSchema::kSiteJobsLeaseUntilUs));
    result.requestedBy = text(DbSchema::kSiteJobsRequestedBy);
    result.confirmedBy = text(DbSchema::kSiteJobsConfirmedBy);
    result.confirmedUs = NumberOf(text(DbSchema::kSiteJobsConfirmedUs));
    result.createdUs = std::stoll(text(DbSchema::kSiteJobsCreatedUs));
    result.updatedUs = std::stoll(text(DbSchema::kSiteJobsUpdatedUs));
    return result;
}

// Everything that changes after a job is made. The caller adds the WHERE.
constexpr std::string_view kUpdate =
    "UPDATE site_jobs SET tenant_id = NULLIF($1, '')::BIGINT, "
    "domain_id = NULLIF($2, '')::BIGINT, progress = $3, step = $4, status = $5, detail = $6, "
    "attempts = $7::BIGINT, next_run_us = NULLIF($8, '')::BIGINT, "
    "lease_until_us = $9::BIGINT, confirmed_by = $10, "
    "confirmed_us = NULLIF($11, '')::BIGINT, updated_us = now_us() WHERE id = $12::BIGINT";

bool Update(Transaction& transaction, const SiteJobRow& row, const std::string& andWhere) {
    // Only a running job has a lease.
    const int64_t lease = row.status == DbSchema::kSiteJobRunning ? row.leaseUntilUs : 0;
    return !transaction.RunSqlStatementReturningStringTable(
        std::string(kUpdate) + andWhere + " RETURNING id", TextOf(row.tenantId),
        TextOf(row.domainId), row.progress.ToString(), row.step, row.status, row.detail,
        StringFromInt(row.attempts), TextOf(row.nextRunUs), StringFromInt(lease),
        row.confirmedBy, TextOf(row.confirmedUs), StringFromInt(row.id)).empty();
}

}  // namespace

bool SiteJobRow::IsOpen() const {
    return status == DbSchema::kSiteJobQueued || status == DbSchema::kSiteJobRunning ||
        status == DbSchema::kSiteJobWaiting;
}

SiteJobs::SiteJobs(DatabaseHelper databaseHelper) : databaseHelper_(std::move(databaseHelper)) {}

int64_t SiteJobs::Insert(Transaction& transaction, const SiteJobRow& row) {
    return std::stoll(transaction.RunSqlStatementReturningOneValue(
        "INSERT INTO site_jobs (kind, site_key, tenant_id, domain_id, request, progress, step, "
        "status, detail, next_run_us, requested_by) VALUES ($1, $2, NULLIF($3, '')::BIGINT, "
        "NULLIF($4, '')::BIGINT, $5, $6, $7, $8, $9, NULLIF($10, '')::BIGINT, $11) RETURNING id",
        row.kind, row.siteKey, TextOf(row.tenantId), TextOf(row.domainId),
        row.request.ToString(), row.progress.ToString(), row.step, row.status, row.detail,
        TextOf(row.nextRunUs), row.requestedBy));
}

std::optional<SiteJobRow> SiteJobs::LookupById(Transaction& transaction, int64_t id) const {
    const KeyValueTable row = DbCrud::LookupRowByValue(transaction, databaseHelper_,
        DbSchema::kSiteJobsTable, DbSchema::kSiteJobsId, StringFromInt(id));
    return row.empty() ? std::nullopt : std::optional(RowFromKeyValueTable(row));
}

std::optional<SiteJobRow> SiteJobs::LookupForChange(Transaction& transaction, int64_t id) const {
    const KeyValueTableArray rows = transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT * FROM site_jobs WHERE id = $1 FOR UPDATE", StringFromInt(id));
    return rows.empty() ? std::nullopt : std::optional(RowFromKeyValueTable(rows.front()));
}

std::vector<SiteJobRow> SiteJobs::ListBySite(
    Transaction& transaction, std::string_view siteKey) const {
    std::vector<SiteJobRow> result;
    for (const KeyValueTable& row : transaction.RunSqlStatementReturningKeyValueTableArray(
             "SELECT * FROM site_jobs WHERE site_key = $1 ORDER BY id", siteKey)) {
        result.push_back(RowFromKeyValueTable(row));
    }
    return result;
}

std::optional<SiteJobRow> SiteJobs::Claim(
    Transaction& transaction, int64_t nowUs, int64_t leaseUntilUs) {
    // One claim at a time: two workers could otherwise take two jobs of one site,
    // neither seeing the other's.
    transaction.RunSqlStatementReturningStringTable(
        "SELECT pg_advisory_xact_lock(hashtext('honuware_site_jobs_claim'))");
    const KeyValueTableArray rows = transaction.RunSqlStatementReturningKeyValueTableArray(
        "UPDATE site_jobs SET status = 'running', lease_until_us = $2::BIGINT, "
        "updated_us = now_us() WHERE id = ("
        " SELECT job.id FROM site_jobs job"
        " WHERE ((job.status IN ('queued', 'waiting') AND job.next_run_us <= $1::BIGINT)"
        "   OR (job.status = 'running' AND job.lease_until_us < $1::BIGINT))"
        " AND NOT EXISTS (SELECT 1 FROM site_jobs other"
        "   WHERE other.site_key = job.site_key AND other.id <> job.id"
        "   AND (other.status = 'running'"
        "     OR (other.id < job.id AND other.status = 'queued')"
        "     OR (other.id < job.id AND other.status = 'waiting' AND NOT ("
        "       other.kind = 'add_domain' AND job.kind IN ('suspend_site', 'resume_site')))))"
        " ORDER BY job.next_run_us NULLS FIRST, job.id LIMIT 1) RETURNING *",
        StringFromInt(nowUs), StringFromInt(leaseUntilUs));
    return rows.empty() ? std::nullopt : std::optional(RowFromKeyValueTable(rows.front()));
}

bool SiteJobs::RenewLease(Transaction& transaction, SiteJobRow& row, int64_t leaseUntilUs) {
    if (transaction.RunSqlStatementReturningStringTable(
            "UPDATE site_jobs SET lease_until_us = $1::BIGINT WHERE id = $2 AND "
            "status = 'running' AND lease_until_us = $3 RETURNING id",
            StringFromInt(leaseUntilUs), StringFromInt(row.id),
            StringFromInt(row.leaseUntilUs)).empty()) {
        return false;
    }
    row.leaseUntilUs = leaseUntilUs;
    return true;
}

bool SiteJobs::SaveClaimed(Transaction& transaction, const SiteJobRow& row) {
    return Update(transaction, row, " AND status = 'running' AND lease_until_us = " +
        StringFromInt(row.leaseUntilUs));
}

void SiteJobs::Save(Transaction& transaction, const SiteJobRow& row) {
    if (!Update(transaction, row, "")) {
        throw std::runtime_error("No site job has the id " + StringFromInt(row.id));
    }
}

void SiteJobs::ForgetDomain(Transaction& transaction, int64_t domainId) {
    transaction.RunSqlStatement(
        "UPDATE site_jobs SET domain_id = NULL WHERE domain_id = $1", StringFromInt(domainId));
}

void SiteJobs::AddEvent(Transaction& transaction, int64_t jobId, std::string_view step,
    std::string_view outcome, std::string_view message) {
    transaction.RunSqlStatement(
        "INSERT INTO site_job_events (job_id, step, outcome, message) VALUES ($1, $2, $3, $4)",
        StringFromInt(jobId), step, outcome, message);
}

std::vector<SiteJobEventRow> SiteJobs::ListEvents(Transaction& transaction, int64_t jobId) const {
    std::vector<SiteJobEventRow> result;
    for (const KeyValueTable& row : transaction.RunSqlStatementReturningKeyValueTableArray(
             "SELECT * FROM site_job_events WHERE job_id = $1 ORDER BY id",
             StringFromInt(jobId))) {
        SiteJobEventRow event;
        event.id = std::stoll(row.at(Name(DbSchema::kSiteJobEventsId)));
        event.jobId = jobId;
        event.step = row.at(Name(DbSchema::kSiteJobEventsStep));
        event.outcome = row.at(Name(DbSchema::kSiteJobEventsOutcome));
        event.message = row.at(Name(DbSchema::kSiteJobEventsMessage));
        event.createdUs = std::stoll(row.at(Name(DbSchema::kSiteJobEventsCreatedUs)));
        result.push_back(event);
    }
    return result;
}

}  // namespace TableHelpers
