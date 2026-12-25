#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "db_schema/site_jobs.h"
#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"
#include "util/json_value.h"

namespace TableHelpers {

// One row of the control database's `site_jobs` (db_schema/site_jobs.h).
struct SiteJobRow {
    int64_t id = 0;
    std::string kind;
    std::string siteKey;
    std::optional<int64_t> tenantId;
    std::optional<int64_t> domainId;
    Json::Value request = Json::JsonObject{};
    Json::Value progress = Json::JsonObject{};
    std::string step;
    std::string status = std::string(DbSchema::kSiteJobQueued);
    std::string detail;
    int64_t attempts = 0;
    std::optional<int64_t> nextRunUs = 0;  // std::nullopt: only a person moves it on
    int64_t leaseUntilUs = 0;
    std::string requestedBy;
    std::string confirmedBy;
    std::optional<int64_t> confirmedUs;
    int64_t createdUs = 0;  // read only
    int64_t updatedUs = 0;  // read only

    // Queued, running or waiting.
    bool IsOpen() const;
};

struct SiteJobEventRow {
    int64_t id = 0;
    int64_t jobId = 0;
    std::string step;
    std::string outcome;
    std::string message;
    int64_t createdUs = 0;
};

// The control database's `site_jobs` and `site_job_events`. Constructed with the
// CONTROL database's DatabaseHelper; every method takes the active Transaction.
class SiteJobs {
public:
    explicit SiteJobs(DatabaseHelper databaseHelper);

    int64_t Insert(Transaction& transaction, const SiteJobRow& row);
    std::optional<SiteJobRow> LookupById(Transaction& transaction, int64_t id) const;
    // The same, holding the row until the transaction ends, to change it.
    std::optional<SiteJobRow> LookupForChange(Transaction& transaction, int64_t id) const;
    // A site's jobs, oldest first.
    std::vector<SiteJobRow> ListBySite(Transaction& transaction, std::string_view siteKey) const;

    // Takes the next job that's due and returns it as `running`, leased until
    // `leaseUntilUs`; std::nullopt when there's none. A running job whose lease ran
    // out is due: its worker is gone.
    //
    // One site's jobs run in the order they were asked for, and never two at once.
    // One exception: suspending or resuming a site doesn't wait behind its domains'
    // jobs. One can wait a month for DNS, with the others queued behind it.
    std::optional<SiteJobRow> Claim(
        Transaction& transaction, int64_t nowUs, int64_t leaseUntilUs);

    // Moves the lease of a job this worker holds, and `row` with it. False, having
    // changed nothing, when it isn't this worker's any more.
    bool RenewLease(Transaction& transaction, SiteJobRow& row, int64_t leaseUntilUs);

    // Saves a job this worker holds. False, having changed nothing, when it isn't
    // this worker's any more: the lease ran out and another took it.
    bool SaveClaimed(Transaction& transaction, const SiteJobRow& row);

    // Saves a job read with LookupForChange in this transaction.
    void Save(Transaction& transaction, const SiteJobRow& row);

    // Before a domain is deleted: its jobs keep their history, and its name.
    void ForgetDomain(Transaction& transaction, int64_t domainId);

    void AddEvent(Transaction& transaction, int64_t jobId, std::string_view step,
        std::string_view outcome, std::string_view message);
    // A job's events, oldest first.
    std::vector<SiteJobEventRow> ListEvents(Transaction& transaction, int64_t jobId) const;

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
