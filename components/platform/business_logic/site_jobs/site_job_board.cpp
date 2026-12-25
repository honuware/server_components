#include "site_job_board.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <utility>

#include "business_logic/site_jobs/site_job_steps.h"
#include "db_schema/tenants.h"
#include "sql_util/table_helpers/tenant_domains.h"
#include "sql_util/table_helpers/tenants.h"
#include "util/clock.h"
#include "util/domain_name.h"
#include "util/json_util.h"

namespace SiteJobs {
namespace {

using TableHelpers::SiteJobRow;
using TableHelpers::TenantDomainRow;
using TableHelpers::TenantRow;

constexpr int64_t kLongestTtlSeconds = 2147483647;

TenantRow SiteOrThrow(
    Transaction& transaction, DatabaseHelper controlDatabaseHelper, std::string_view siteKey) {
    const std::optional<TenantRow> site =
        TableHelpers::Tenants(controlDatabaseHelper).LookupBySiteKey(transaction, siteKey);
    if (!site) {
        throw std::runtime_error("There's no site '" + std::string(siteKey) + "'");
    }
    if (site->status == DbSchema::kTenantStatusProvisioning) {
        throw std::runtime_error("The site '" + std::string(siteKey) + "' isn't set up yet");
    }
    return *site;
}

// What the domain setup in `job` is about: every name it adds.
std::vector<std::string> NamesOf(const SiteJobRow& job) {
    if (job.kind == DbSchema::kSiteJobAddDomain) {
        return AddDomainFromJson(job.request).Names();
    }
    if (job.kind == DbSchema::kSiteJobRemoveDomain) {
        return {Json::TextMember(job.request, "domain")};
    }
    return {};
}

void CheckAddedRecord(const Util::DnsRecordSet& record, const AddDomainRequest& request) {
    static const std::set<std::string> types = {
        "A", "AAAA", "CNAME", "MX", "TXT", "CAA", "SRV", "NS"};
    const std::string bare = request.BareDomain();
    const std::string end = "." + bare;
    const bool isWildcard = record.name.rfind("*.", 0) == 0;
    std::string plain = isWildcard ? record.name.substr(2) : record.name;
    // "_dmarc" and "_domainkey" aren't host names, but are names in DNS.
    std::replace(plain.begin(), plain.end(), '_', 'x');
    const bool isInside = record.name == bare ||
        (record.name.size() > end.size() &&
            record.name.compare(record.name.size() - end.size(), end.size(), end) == 0);
    if (!isInside || !Util::IsDomainName(plain)) {
        throw std::invalid_argument("'" + record.name + "' isn't a name in " + bare);
    }
    if (!types.count(record.type) ||
        (record.type == "NS" && (record.name == bare || isWildcard))) {
        throw std::invalid_argument("A " + record.type + " record can't be added here");
    }
    if (record.values.empty() || !record.aliasDnsName.empty() ||
        std::any_of(record.values.begin(), record.values.end(),
            [](const std::string& value) { return value.empty(); })) {
        throw std::invalid_argument("The record for " + record.name + " has no value");
    }
    const std::vector<std::string> names = request.Names();
    if (std::find(names.begin(), names.end(), record.name) != names.end() &&
        (record.type == "A" || record.type == "AAAA" || record.type == "CNAME")) {
        throw std::invalid_argument(record.name + " is about to point at the site itself");
    }
    if (std::any_of(names.begin(), names.end(), [&](const std::string& name) {
            return record.name == "_cf-challenge." + name; })) {
        throw std::invalid_argument(record.name + " is added for the site already");
    }
    std::set<std::string> values;
    for (const std::string& value : record.values) {
        if (!Util::IsDnsValue(record.type, value)) {
            throw std::invalid_argument("'" + value + "' isn't a value for a record of type " +
                record.type + (record.type == "MX" ? ": give it like 10 mail.example.com." : ""));
        }
        if (!values.insert(value).second) {
            throw std::invalid_argument("The record for " + record.name + " has '" + value +
                "' twice");
        }
    }
    if (record.type == "CNAME" && record.values.size() > 1) {
        throw std::invalid_argument("The CNAME record for " + record.name +
            " can only have one value");
    }
    if (record.ttlSeconds < 0 || record.ttlSeconds > kLongestTtlSeconds) {
        throw std::invalid_argument("The record for " + record.name +
            " can't be kept for that long");
    }
}

// What Route 53 refuses of records that are each right by themselves.
void CheckTogether(const std::vector<Util::DnsRecordSet>& added,
    const std::vector<Util::DnsRecordSet>& copied) {
    std::set<std::pair<std::string, std::string>> addedKeys;
    std::map<std::string, std::set<std::string>> typesOf;
    for (const Util::DnsRecordSet& record : added) {
        if (!addedKeys.emplace(record.name, record.type).second) {
            throw std::invalid_argument("There are two " + record.type + " records for " +
                record.name + ": give one, with all of its values");
        }
        typesOf[record.name].insert(record.type);
    }
    for (const Util::DnsRecordSet& record : copied) {
        typesOf[record.name].insert(record.type);
    }
    for (const Util::DnsRecordSet& record : added) {
        const std::set<std::string>& types = typesOf[record.name];
        if (types.count("CNAME") && types.size() > 1) {
            throw std::invalid_argument(record.name + " would have a CNAME record and another "
                "one, copied or added, and a CNAME has to be a name's only record");
        }
    }
}

}  // namespace

JobBoard::JobBoard(DatabaseHelper controlDatabaseHelper, std::string platformDomain)
    : controlDatabaseHelper_(controlDatabaseHelper), platformDomain_(std::move(platformDomain)),
      jobs_(controlDatabaseHelper) {}

int64_t JobBoard::Add(Transaction& transaction, std::string_view kind,
    const std::string& siteKey, const Json::Value& request, std::string_view by) {
    SiteJobRow job;
    job.kind = std::string(kind);
    job.siteKey = siteKey;
    job.request = request;
    job.step = StepsOf(job).front();
    job.requestedBy = std::string(by);
    if (const auto site = TableHelpers::Tenants(controlDatabaseHelper_)
            .LookupBySiteKey(transaction, siteKey)) {
        job.tenantId = site->id;
    }
    const int64_t id = jobs_.Insert(transaction, job);
    jobs_.AddEvent(transaction, id, job.step, DbSchema::kSiteJobEventPerson,
        "Asked for by " + job.requestedBy);
    return id;
}

int64_t JobBoard::CreateSite(
    Transaction& transaction, const CreateSiteRequest& request, std::string_view by) {
    CheckCreateSite(request);
    const std::string address = request.siteKey + "." + platformDomain_;
    if (TableHelpers::Tenants(controlDatabaseHelper_)
            .LookupBySiteKey(transaction, request.siteKey) ||
        TableHelpers::TenantDomains(controlDatabaseHelper_)
            .LookupByDomain(transaction, address)) {
        throw std::runtime_error("The site key '" + request.siteKey + "' is taken");
    }
    for (const SiteJobRow& job : jobs_.ListBySite(transaction, request.siteKey)) {
        if (job.IsOpen()) {
            throw std::runtime_error("The site '" + request.siteKey + "' is being set up already");
        }
    }
    return Add(transaction, DbSchema::kSiteJobCreateSite, request.siteKey, ToJson(request), by);
}

int64_t JobBoard::AddDomain(
    Transaction& transaction, const AddDomainRequest& request, std::string_view by) {
    CheckAddDomain(request, platformDomain_);
    const TenantRow site = SiteOrThrow(transaction, controlDatabaseHelper_, request.siteKey);
    const std::vector<SiteJobRow> jobs = jobs_.ListBySite(transaction, request.siteKey);
    for (const std::string& name : request.Names()) {
        const std::optional<TenantDomainRow> row =
            TableHelpers::TenantDomains(controlDatabaseHelper_).LookupByDomain(transaction, name);
        if (row && row->tenantId != site.id) {
            throw std::runtime_error(name + " is another site's already");
        }
        if (row && row->status == DbSchema::kDomainStatusActive) {
            throw std::runtime_error(name + " is this site's already");
        }
        for (const SiteJobRow& job : jobs) {
            const std::vector<std::string> busy = NamesOf(job);
            if (job.IsOpen() && std::find(busy.begin(), busy.end(), name) != busy.end()) {
                throw std::runtime_error(name + " is being set up already");
            }
        }
    }
    return Add(transaction, DbSchema::kSiteJobAddDomain, request.siteKey, ToJson(request), by);
}

int64_t JobBoard::RemoveDomain(Transaction& transaction, std::string_view siteKey,
    std::string_view domain, std::string_view by) {
    const TenantRow site = SiteOrThrow(transaction, controlDatabaseHelper_, siteKey);
    const std::string name(domain);
    const std::optional<TenantDomainRow> row =
        TableHelpers::TenantDomains(controlDatabaseHelper_).LookupByDomain(transaction, name);
    if (!row || row->tenantId != site.id) {
        throw std::runtime_error("'" + name + "' isn't one of this site's domains");
    }
    if (row->isPrimary) {
        throw std::runtime_error(
            name + " is the site's primary address: make another the primary first");
    }
    if (row->dnsMode == DbSchema::kDnsModePlatform) {
        throw std::runtime_error(name + " is the site's address on the platform, and stays");
    }
    for (const SiteJobRow& job : jobs_.ListBySite(transaction, siteKey)) {
        const std::vector<std::string> busy = NamesOf(job);
        if (job.IsOpen() && std::find(busy.begin(), busy.end(), name) != busy.end()) {
            throw std::runtime_error("There's a job for " + name + " already: cancel it first");
        }
    }
    return Add(transaction, DbSchema::kSiteJobRemoveDomain, site.siteKey,
        Json::JsonObject{{"site_key", site.siteKey}, {"domain", name}}, by);
}

int64_t JobBoard::SuspendSite(
    Transaction& transaction, std::string_view siteKey, std::string_view by) {
    const TenantRow site = SiteOrThrow(transaction, controlDatabaseHelper_, siteKey);
    return Add(transaction, DbSchema::kSiteJobSuspendSite, site.siteKey,
        Json::JsonObject{{"site_key", site.siteKey}}, by);
}

int64_t JobBoard::ResumeSite(
    Transaction& transaction, std::string_view siteKey, std::string_view by) {
    const TenantRow site = SiteOrThrow(transaction, controlDatabaseHelper_, siteKey);
    return Add(transaction, DbSchema::kSiteJobResumeSite, site.siteKey,
        Json::JsonObject{{"site_key", site.siteKey}}, by);
}

SiteJobRow JobBoard::JobOrThrow(Transaction& transaction, int64_t jobId) {
    const std::optional<SiteJobRow> job = jobs_.LookupForChange(transaction, jobId);
    if (!job) {
        throw std::runtime_error("There's no job " + std::to_string(jobId));
    }
    return *job;
}

std::vector<std::string> JobBoard::AskedForSince(Transaction& transaction, const SiteJobRow& job) {
    const std::vector<std::string> names = NamesOf(job);
    std::vector<std::string> since;
    for (const SiteJobRow& other : jobs_.ListBySite(transaction, job.siteKey)) {
        const bool didNothing = other.status == DbSchema::kSiteJobCancelled &&
            other.attempts == 0 && other.step == StepsOf(other).front();
        if (other.id <= job.id || didNothing) continue;
        for (const std::string& name : NamesOf(other)) {
            if (std::find(names.begin(), names.end(), name) != names.end()) since.push_back(name);
        }
    }
    return since;
}

void JobBoard::Retry(Transaction& transaction, int64_t jobId, std::string_view by) {
    SiteJobRow job = JobOrThrow(transaction, jobId);
    if (job.status != DbSchema::kSiteJobFailed) {
        throw std::runtime_error("Only a failed job can be tried again: this one is " + job.status);
    }
    const std::vector<std::string> since = AskedForSince(transaction, job);
    if (!since.empty()) {
        throw std::runtime_error("A newer job added or removed " + since.front() +
            " after this one failed, so this one can't be tried again. If the domain is still "
            "wanted and no job is adding it, add it again");
    }
    job.status = std::string(DbSchema::kSiteJobQueued);
    job.detail.clear();
    job.attempts = 0;
    job.nextRunUs = 0;
    job.progress["waiting"] = Json::JsonObject{};  // its waits start over
    jobs_.Save(transaction, job);
    SetUnfinishedDomains(
        transaction, controlDatabaseHelper_, job, DbSchema::kDomainStatusPendingDns, "");
    jobs_.AddEvent(transaction, jobId, job.step, DbSchema::kSiteJobEventPerson,
        "Tried again by " + std::string(by));
}

void JobBoard::Cancel(Transaction& transaction, int64_t jobId, std::string_view by) {
    SiteJobRow job = JobOrThrow(transaction, jobId);
    if (job.status != DbSchema::kSiteJobQueued && job.status != DbSchema::kSiteJobWaiting &&
        job.status != DbSchema::kSiteJobFailed) {
        throw std::runtime_error("This job is " + job.status + ", so it can't be cancelled");
    }
    job.status = std::string(DbSchema::kSiteJobCancelled);
    job.detail = "Cancelled by " + std::string(by) + ". What it had made was left.";
    jobs_.Save(transaction, job);
    SetUnfinishedDomains(transaction, controlDatabaseHelper_, job,
        DbSchema::kDomainStatusFailed, "Its setup was cancelled",
        AskedForSince(transaction, job));
    jobs_.AddEvent(transaction, jobId, job.step, DbSchema::kSiteJobEventPerson,
        "Cancelled by " + std::string(by));
}

void JobBoard::ConfirmRecords(Transaction& transaction, int64_t jobId, std::string_view by,
    const std::vector<Util::DnsRecordSet>& added) {
    SiteJobRow job = JobOrThrow(transaction, jobId);
    if (job.step != kStepConfirmRecords || job.status != DbSchema::kSiteJobWaiting) {
        throw std::runtime_error("This job has no copied DNS records to confirm now");
    }
    if (by.empty()) {
        throw std::invalid_argument("Somebody has to confirm the records");
    }
    const AddDomainRequest request = AddDomainFromJson(job.request);
    std::vector<Util::DnsRecordSet> written = added;
    Json::JsonArray records;
    for (Util::DnsRecordSet& record : written) {
        if (record.type == "TXT") {
            for (std::string& value : record.values) {
                if (!value.empty()) value = Util::QuotedTxtValue(value);
            }
        }
        CheckAddedRecord(record, request);
        records.push_back(Util::JsonFromDnsRecord(record));
    }
    std::vector<Util::DnsRecordSet> copied;
    for (const Json::Value& item : Json::ArrayMember(job.progress, "copied_records")) {
        copied.push_back(Util::DnsRecordFromJson(item));
    }
    CheckTogether(written, copied);
    job.progress["added_records"] = records;
    job.confirmedBy = std::string(by);
    job.confirmedUs = Util::NowUs();
    job.nextRunUs = 0;
    jobs_.Save(transaction, job);
    jobs_.AddEvent(transaction, jobId, job.step, DbSchema::kSiteJobEventPerson,
        "The copied records were confirmed by " + job.confirmedBy + ", who added " +
            std::to_string(records.size()));
}

}  // namespace SiteJobs
