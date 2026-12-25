#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "business_logic/site_jobs/site_job_requests.h"
#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"
#include "sql_util/table_helpers/site_jobs.h"
#include "util/dns_record.h"

namespace SiteJobs {

// What a console may ask of clients' sites. Each method only writes a job, in the
// CONTROL database's transaction it's given; a worker with AWS access does the work.
//
// They return the job's id. They throw std::invalid_argument or std::runtime_error,
// having changed nothing, with a sentence for the person who asked. `by` is who that
// was, for the job's history.
class JobBoard {
public:
    JobBoard(DatabaseHelper controlDatabaseHelper, std::string platformDomain);

    int64_t CreateSite(
        Transaction& transaction, const CreateSiteRequest& request, std::string_view by);
    int64_t AddDomain(
        Transaction& transaction, const AddDomainRequest& request, std::string_view by);
    // Refused for the site's primary address.
    int64_t RemoveDomain(Transaction& transaction, std::string_view siteKey,
        std::string_view domain, std::string_view by);
    int64_t SuspendSite(Transaction& transaction, std::string_view siteKey, std::string_view by);
    int64_t ResumeSite(Transaction& transaction, std::string_view siteKey, std::string_view by);

    // Runs a failed job again, from the step it failed at. Refused for a domain that
    // a newer job has added or removed since: that one goes on from where it is now.
    void Retry(Transaction& transaction, int64_t jobId, std::string_view by);
    // Stops a job that isn't running. What it made stays, and a domain a newer job is
    // about isn't touched.
    void Cancel(Transaction& transaction, int64_t jobId, std::string_view by);
    // A person has checked the DNS records copied into a new zone against the
    // domain's old DNS. `added` are ones the copy missed: they go into the zone too,
    // in place of a copied one of the same name and type.
    void ConfirmRecords(Transaction& transaction, int64_t jobId, std::string_view by,
        const std::vector<Util::DnsRecordSet>& added = {});

private:
    int64_t Add(Transaction& transaction, std::string_view kind, const std::string& siteKey,
        const Json::Value& request, std::string_view by);
    TableHelpers::SiteJobRow JobOrThrow(Transaction& transaction, int64_t jobId);
    // The domains of `job` that a newer job is about too. One that was cancelled
    // before it did anything doesn't count.
    std::vector<std::string> AskedForSince(
        Transaction& transaction, const TableHelpers::SiteJobRow& job);

    DatabaseHelper controlDatabaseHelper_;
    std::string platformDomain_;
    TableHelpers::SiteJobs jobs_;
};

}  // namespace SiteJobs
