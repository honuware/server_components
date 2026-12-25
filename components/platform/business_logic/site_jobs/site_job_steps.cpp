#include "site_job_steps.h"

#include <algorithm>
#include <map>
#include <set>
#include <utility>

#include "business_logic/tenancy/provisioning.h"
#include "db_schema/site_jobs.h"
#include "db_schema/tenants.h"
#include "sql_util/table_helpers/tenant_domains.h"
#include "sql_util/table_helpers/tenants.h"
#include "util/clock.h"
#include "util/json_util.h"
#include "util/types.h"

namespace SiteJobs {
namespace {

using Json::JsonArray;
using Json::JsonObject;
using Json::TextArrayMember;
using Json::TextMember;
using TableHelpers::SiteJobRow;
using TableHelpers::TenantDomainRow;
using TableHelpers::TenantDomains;
using TableHelpers::TenantRow;
using TableHelpers::Tenants;
using Util::DnsRecordSet;

constexpr int64_t kSecondUs = 1000000;
constexpr int64_t kMinuteUs = 60 * kSecondUs;
constexpr int64_t kHourUs = 60 * kMinuteUs;
constexpr int64_t kDayUs = 24 * kHourUs;

// Every hosted zone a job makes starts its caller reference with this, so a zone
// somebody made by hand is never taken for one of ours.
constexpr std::string_view kZoneReference = "honuware-site-job-";

// Under a domain, where a wildcard record would answer and nothing else.
constexpr std::string_view kWildcardProbe = "honuware-dns-check";

StepResult Go(std::string detail = {}) { return {StepResult::Next::Go, std::move(detail), 0}; }
StepResult Later(int64_t waitUs, std::string detail) {
    return {StepResult::Next::Later, std::move(detail), waitUs};
}

// Its name in CloudFront, so it's found again without having saved its id. Names
// there have at least 3 characters; a site key may have 1.
std::string DistributionTenantName(const std::string& siteKey) { return "site-" + siteKey; }

bool Contains(const std::vector<std::string>& list, std::string_view wanted) {
    return std::find(list.begin(), list.end(), wanted) != list.end();
}

std::string Joined(const std::vector<std::string>& list) {
    std::string text;
    for (const std::string& item : list) {
        text += (text.empty() ? "" : ", ") + item;
    }
    return text;
}

bool DatabaseExists(DatabaseHelper& noDatabaseHelper, const std::string& name) {
    bool exists = false;
    noDatabaseHelper.RunInTransaction("SiteJobs.databaseExists", [&](Transaction& transaction) {
        exists = transaction.RunSqlStatementReturningOneValue(
            "SELECT COUNT(*) FROM pg_database WHERE datname = $1", name) != "0";
    });
    return exists;
}

// A lock that lasts as long as `connection`, or until it's given back. It goes with
// a program that crashed.
bool TryLock(DatabaseHelper& connection, const std::string& name) {
    bool locked = false;
    connection.RunInTransaction("SiteJobs.lock", [&](Transaction& transaction) {
        locked = transaction.RunSqlStatementReturningOneValue(
            "SELECT pg_try_advisory_lock(hashtext($1))", name) == "t";
    });
    return locked;
}

void Unlock(DatabaseHelper& connection, const std::string& name) {
    connection.RunInTransaction("SiteJobs.unlock", [&](Transaction& transaction) {
        transaction.RunSqlStatementReturningOneValue(
            "SELECT pg_advisory_unlock(hashtext($1))", name);
    });
}

Aws::DistributionTenant TenantOrThrow(Aws::CloudFrontClient& cloudFront, const SiteJobRow& job) {
    const auto tenant = cloudFront.GetDistributionTenant(DistributionTenantName(job.siteKey));
    if (!tenant) {
        throw CannotSucceed("The site '" + job.siteKey + "' has no '" +
            DistributionTenantName(job.siteKey) + "' in CloudFront, so it can't have a domain "
            "of its own here");
    }
    return *tenant;
}

JsonObject RecordToAdd(const std::string& type, const std::string& name,
    const std::string& value, const std::string& choice = {}) {
    return {{"type", type}, {"name", name}, {"value", value}, {"choice", choice}};
}

// The names whose DNS sets a site's email up, or proves who may send it, and the
// ones a website or a mail program is often at. "" is the domain itself.
struct NamesToLookUp {
    std::vector<std::string> hosts = {"", "mail", "webmail", "smtp", "imap", "pop",
        "autodiscover", "autoconfig", "ftp", "blog", "shop"};
    std::vector<std::string> mailTexts = {"_dmarc", "_mta-sts", "_smtp._tls",
        "default._bimi"};
    std::vector<std::string> signers = {"default", "google", "selector1", "selector2", "s1",
        "s2", "k1", "k2", "k3", "dkim", "mail", "smtp", "mx", "zoho", "zmail", "protonmail",
        "protonmail2", "protonmail3", "fm1", "fm2", "fm3", "sig1", "everlytickey1",
        "everlytickey2", "mandrill", "mte1", "mte2"};
};

// Reads what a domain has in public DNS now. It can't list a domain's records,
// only ask for names it can think of.
class PublicRecords {
public:
    PublicRecords(Util::PublicDns& dns, const std::string& domain) : dns_(dns), domain_(domain) {}

    std::vector<DnsRecordSet> ReadAll() {
        // A wildcard answers for every name nobody made, so it's copied once and
        // then not mistaken for the records of each name asked about.
        for (const DnsRecordSet& record :
             Read(std::string(kWildcardProbe), {"CNAME", "A", "AAAA", "TXT", "MX"})) {
            wildcard_[record.type] = record.values;
            DnsRecordSet copy = record;
            copy.name = "*." + domain_;
            found_.push_back(copy);
        }
        const NamesToLookUp names;
        for (const std::string& name : names.hosts) {
            Add(name, name.empty()
                ? std::vector<std::string>{"A", "AAAA", "MX", "TXT", "CAA"}
                : std::vector<std::string>{"CNAME", "A", "AAAA", "MX", "TXT"});
        }
        Add("www", {"CNAME", "A", "AAAA", "TXT"});
        for (const std::string& name : names.mailTexts) {
            Add(name, {"CNAME", "TXT"});
        }
        for (const std::string& name : names.signers) {
            Add(name + "._domainkey", {"CNAME", "TXT"});
        }
        return found_;
    }

private:
    // A CNAME stands alone, so nothing else is asked about its name.
    std::vector<DnsRecordSet> Read(
        const std::string& label, const std::vector<std::string>& types) {
        const std::string name = label.empty() ? domain_ : label + "." + domain_;
        std::vector<DnsRecordSet> records;
        for (const std::string& type : types) {
            if (auto record = dns_.Lookup(name, type)) {
                record->name = name;
                record->ttlSeconds = 300;  // what's left of its own is the resolver's
                records.push_back(*record);
                if (type == "CNAME") break;
            }
        }
        return records;
    }

    void Add(const std::string& label, const std::vector<std::string>& types) {
        const std::vector<DnsRecordSet> records = Read(label, types);
        if (label.empty() || !IsWildcards(records, types)) {
            found_.insert(found_.end(), records.begin(), records.end());
        }
    }

    // Whether all that was read of a name is the wildcard's answer. A name with one
    // record of its own gets nothing from the wildcard, so then every record is its
    // own, even one that's the same as the wildcard's.
    bool IsWildcards(const std::vector<DnsRecordSet>& records,
        const std::vector<std::string>& types) const {
        std::map<std::string, std::vector<std::string>> read;
        for (const DnsRecordSet& record : records) read[record.type] = record.values;
        std::map<std::string, std::vector<std::string>> wildcards;
        for (const auto& [type, values] : wildcard_) {
            if (std::find(types.begin(), types.end(), type) != types.end()) {
                wildcards[type] = values;
            }
        }
        return read == wildcards;
    }

    Util::PublicDns& dns_;
    std::string domain_;
    std::map<std::string, std::vector<std::string>> wildcard_;
    std::vector<DnsRecordSet> found_;
};

bool IsAddress(const DnsRecordSet& record) {
    return record.type == "A" || record.type == "AAAA" || record.type == "CNAME";
}

// A domain's CAA records say which authorities may make certificates for it. With
// some, and none of them Amazon, the certificate would be refused.
bool ForbidsOurCertificates(const std::vector<DnsRecordSet>& records) {
    for (const DnsRecordSet& record : records) {
        if (record.type != "CAA") continue;
        bool names = false;
        for (const std::string& value : record.values) {
            if (value.find("issue") == std::string::npos) continue;
            names = true;
            if (value.find("amazon") != std::string::npos ||
                value.find("awstrust.com") != std::string::npos) {
                return false;
            }
        }
        if (names) return true;
    }
    return false;
}

std::string Described(const std::vector<DnsRecordSet>& records) {
    std::string text;
    for (const DnsRecordSet& record : records) {
        for (const std::string& value : record.values) {
            text += "\n" + record.type + "  " + record.name + "  " + value;
        }
    }
    return text;
}

}  // namespace

std::vector<std::string> StepsOf(const SiteJobRow& job) {
    std::vector<std::string_view> steps;
    const auto add = [&](std::initializer_list<std::string_view> more) {
        steps.insert(steps.end(), more);
    };
    if (job.kind == DbSchema::kSiteJobCreateSite) {
        add({kStepCheckRequest, kStepMakeSite, kStepMakeAddress, kStepWaitDeployed,
            kStepCheckHealth});
    } else if (job.kind == DbSchema::kSiteJobAddDomain) {
        const AddDomainRequest request = AddDomainFromJson(job.request);
        const bool inRoute53 = request.dnsMode == DbSchema::kDnsModeRoute53;
        add({kStepSaveDomain});
        if (inRoute53) {
            add({kStepCreateZone, kStepCopyRecords, kStepConfirmRecords, kStepAddRecords});
        }
        const std::string_view show = inRoute53 ? kStepShowNameServers : kStepShowRecords;
        if (request.hasWebsite) {
            // Their website goes on until DNS moves, so the certificate comes first.
            add({kStepRequestCertificate, kStepWaitCertificate, kStepAttachCertificate, show,
                kStepWaitDns});
        } else {
            add({show, kStepWaitDns, kStepRequestCertificate, kStepWaitCertificate,
                kStepAttachCertificate});
        }
        add({kStepMakePrimary});
    } else if (job.kind == DbSchema::kSiteJobRemoveDomain) {
        add({kStepLeaveCloudFront, kStepForgetDomain});
    } else if (job.kind == DbSchema::kSiteJobSuspendSite) {
        add({kStepSetStatus, kStepSwitchAddress});
    } else {
        // The address first: the site is only called active once it can answer.
        add({kStepSwitchAddress, kStepSetStatus});
    }
    return {steps.begin(), steps.end()};
}

void SetUnfinishedDomains(Transaction& transaction, DatabaseHelper controlDatabaseHelper,
    const SiteJobRow& job, std::string_view status, std::string_view detail,
    const std::vector<std::string>& except) {
    if (job.kind != DbSchema::kSiteJobAddDomain) {
        return;
    }
    TenantDomains domains(controlDatabaseHelper);
    for (const std::string& name : AddDomainFromJson(job.request).Names()) {
        if (Contains(except, name)) continue;
        const std::optional<TenantDomainRow> row = domains.LookupByDomain(transaction, name);
        if (row && job.tenantId == row->tenantId &&
            row->status != DbSchema::kDomainStatusActive) {
            domains.SetStatus(transaction, row->id, status, detail);
        }
    }
}

SiteJobSteps::SiteJobSteps(SiteJobSetup setup) : setup_(std::move(setup)) {
    if (!setup_.nowUs) setup_.nowUs = Util::NowUs;
}

StepResult SiteJobSteps::Run(Job& job) {
    using Step = StepResult (SiteJobSteps::*)(Job&);
    static const std::map<std::string_view, Step> steps = {
        {kStepCheckRequest, &SiteJobSteps::CheckRequest},
        {kStepMakeSite, &SiteJobSteps::MakeSite},
        {kStepMakeAddress, &SiteJobSteps::MakeAddress},
        {kStepWaitDeployed, &SiteJobSteps::WaitDeployed},
        {kStepCheckHealth, &SiteJobSteps::CheckHealth},
        {kStepSaveDomain, &SiteJobSteps::SaveDomain},
        {kStepCreateZone, &SiteJobSteps::CreateZone},
        {kStepCopyRecords, &SiteJobSteps::CopyRecords},
        {kStepConfirmRecords, &SiteJobSteps::ConfirmRecords},
        {kStepAddRecords, &SiteJobSteps::AddRecords},
        {kStepShowNameServers, &SiteJobSteps::ShowNameServers},
        {kStepShowRecords, &SiteJobSteps::ShowRecords},
        {kStepWaitDns, &SiteJobSteps::WaitDns},
        {kStepRequestCertificate, &SiteJobSteps::RequestCertificate},
        {kStepWaitCertificate, &SiteJobSteps::WaitCertificate},
        {kStepAttachCertificate, &SiteJobSteps::AttachCertificate},
        {kStepMakePrimary, &SiteJobSteps::MakePrimary},
        {kStepLeaveCloudFront, &SiteJobSteps::LeaveCloudFront},
        {kStepForgetDomain, &SiteJobSteps::ForgetDomain},
        {kStepSetStatus, &SiteJobSteps::SetStatus},
        {kStepSwitchAddress, &SiteJobSteps::SwitchAddress},
    };
    const auto step = steps.find(job.step);
    if (step == steps.end()) {
        throw CannotSucceed("This worker doesn't know the step '" + job.step + "'");
    }
    return (this->*step->second)(job);
}

// --- What the steps share.

std::string SiteJobSteps::AddressOf(const std::string& siteKey) const {
    return siteKey + "." + setup_.config.platformDomain;
}

std::string SiteJobSteps::RoutingEndpoint() {
    const std::string endpoint = setup_.services.cloudFront
        ->GetConnectionGroup(setup_.config.connectionGroupId).routingEndpoint;
    if (endpoint.empty()) {
        throw std::runtime_error("CloudFront gave no routing endpoint for the connection group");
    }
    return endpoint;
}

int64_t SiteJobSteps::WaitingSinceUs(Job& job) {
    const Json::Value* waiting = nullptr;
    int64_t since = 0;
    if (job.progress.HasChild("waiting", &waiting)) {
        since = Json::IntMember(*waiting, job.step);
    }
    if (since == 0) {
        since = setup_.nowUs();
        job.progress["waiting"][job.step] = since;
    }
    return since;
}

StepResult SiteJobSteps::WaitForDns(Job& job, int64_t firstWaitUs, const std::string& detail,
    std::string_view retryFrom) {
    const int64_t waitedUs = setup_.nowUs() - WaitingSinceUs(job);
    if (waitedUs >= setup_.config.dnsWaitDays * kDayUs) {
        throw CannotSucceed("Nothing changed in " + std::to_string(setup_.config.dnsWaitDays) +
            " days, so this stopped waiting. Try it again once it's done.\n\n" + detail,
            retryFrom);
    }
    return Later(waitedUs < kHourUs ? firstWaitUs : kHourUs, detail);
}

void SiteJobSteps::InControl(const std::function<void(Transaction&)>& work) {
    setup_.controlProvider->RunInTransaction(work);
}

// --- create_site

StepResult SiteJobSteps::CheckRequest(Job& job) {
    const CreateSiteRequest request = CreateSiteFromJson(job.request);
    CheckCreateSite(request);
    if (!setup_.secretsAtRest || !setup_.seedSite || !setup_.siteDatabaseInfo) {
        throw CannotSucceed("This worker wasn't given what it needs to make a site");
    }
    InControl([&](Transaction& transaction) {
        if (Tenants(setup_.controlDatabaseHelper).LookupBySiteKey(transaction, job.siteKey)) {
            throw CannotSucceed("There's a site '" + job.siteKey + "' already");
        }
        if (TenantDomains(setup_.controlDatabaseHelper)
                .LookupByDomain(transaction, AddressOf(job.siteKey))) {
            throw CannotSucceed(AddressOf(job.siteKey) + " is another site's already");
        }
    });
    return Go();
}

// ProvisionTenant drops the database an unfinished site's row names and starts it
// over. A job never deletes a database, so after a setup that stopped half way this
// takes the ROW away instead and makes the site in a database of another name.
// ProvisionTenant then finds neither a row nor a database, and has nothing it may
// drop. A site that was finished before and whose remake stopped is left as it is:
// it keeps its row and its domains, and whoever was remaking it finishes that.
StepResult SiteJobSteps::MakeSite(Job& job) {
    const CreateSiteRequest request = CreateSiteFromJson(job.request);
    DatabaseHelper locks = MakeNoDatabaseHelper();
    if (!TryLock(locks, "honuware_site_job:" + job.siteKey)) {
        throw std::runtime_error("Another worker is still making this site");
    }

    std::optional<TenantRow> site;
    bool hasItsAddress = false;
    InControl([&](Transaction& transaction) {
        site = Tenants(setup_.controlDatabaseHelper).LookupBySiteKey(transaction, job.siteKey);
        const auto address = TenantDomains(setup_.controlDatabaseHelper)
            .LookupByDomain(transaction, AddressOf(job.siteKey));
        hasItsAddress = site && address && address->tenantId == site->id;
    });
    if (site && !hasItsAddress) {
        throw CannotSucceed("Somebody else registered a site '" + job.siteKey + "'");
    }
    if (site && !site->statusBeforeSetup.empty()) {
        throw CannotSucceed("The site '" + job.siteKey + "' was set up before and is being "
            "remade. Finish remaking it, then run this again");
    }
    if (site && site->status != DbSchema::kTenantStatusProvisioning) {
        job.tenantId = site->id;  // made by a run that couldn't say so
        return Go();
    }

    std::vector<std::string> left = TextArrayMember(job.progress, "left_databases");
    if (site) {
        // The lock ProvisionTenant holds while it makes this database.
        const std::string setupLock = "honuware_provision:" + site->databaseName;
        if (!TryLock(locks, setupLock)) {
            throw std::runtime_error(
                "Database '" + site->databaseName + "' is being set up by another program");
        }
        InControl([&](Transaction& transaction) {
            TenantDomains(setup_.controlDatabaseHelper)
                .DeleteForProvisioningTenant(transaction, site->id);
            Tenants(setup_.controlDatabaseHelper).DeleteProvisioning(transaction, site->id);
        });
        Unlock(locks, setupLock);
        if (DatabaseExists(locks, site->databaseName) && !Contains(left, site->databaseName)) {
            left.push_back(site->databaseName);
            job.progress["left_databases"] = Json::JsonFromStringArray(left);
        }
    }

    const std::string wanted = DatabaseNameOf(request);
    std::string databaseName;
    for (int i = 1; i <= 9 && databaseName.empty(); ++i) {
        const std::string name = i == 1 ? wanted : wanted + "_" + std::to_string(i);
        bool taken = DatabaseExists(locks, name);
        InControl([&](Transaction& transaction) {
            taken = taken || Tenants(setup_.controlDatabaseHelper)
                .LookupByDatabaseName(transaction, name).has_value();
        });
        if (!taken) databaseName = name;
    }
    if (databaseName.empty()) {
        throw CannotSucceed("Every database name from '" + wanted + "' to '" + wanted +
            "_9' is taken. Remove the unfinished ones by hand");
    }

    Tenancy::TenantSpec spec;
    spec.siteKey = request.siteKey;
    spec.databaseName = databaseName;
    spec.displayName = request.displayName;
    spec.maxConnections = request.maxConnections;
    spec.firstDomain = Tenancy::FirstDomain{AddressOf(job.siteKey),
        std::string(DbSchema::kDnsModePlatform), std::string(DbSchema::kDomainStatusActive),
        /*isPrimary=*/true};
    spec.settings = request.settings;
    spec.secretsAtRest = setup_.secretsAtRest;
    job.tenantId = Tenancy::ProvisionTenant(setup_.controlProvider, setup_.controlDatabaseHelper,
        spec, setup_.siteDatabaseInfo(databaseName),
        [&](DatabaseHelper database, DbSchema::DatabaseInfo info) {
            setup_.seedSite(database, info, request);
        }, /*force=*/false).tenantId;
    return Go();
}

StepResult SiteJobSteps::MakeAddress(Job& job) {
    const std::string name = DistributionTenantName(job.siteKey);
    Aws::CloudFrontClient& cloudFront = *setup_.services.cloudFront;
    if (cloudFront.GetDistributionTenant(name)) {
        return Go();
    }
    Aws::DistributionTenant tenant;
    tenant.name = name;
    tenant.distributionId = setup_.config.templateId;
    tenant.connectionGroupId = setup_.config.connectionGroupId;
    // The template's wildcard certificate covers it.
    tenant.domains = {{AddressOf(job.siteKey), "", ""}};
    cloudFront.CreateDistributionTenant(tenant);
    return Go();
}

StepResult SiteJobSteps::WaitDeployed(Job& job) {
    if (TenantOrThrow(*setup_.services.cloudFront, job).IsDeployed()) {
        return Go();
    }
    if (setup_.nowUs() - WaitingSinceUs(job) >= kDayUs) {
        throw CannotSucceed("CloudFront hasn't deployed " + AddressOf(job.siteKey) + " in a day");
    }
    return Later(30 * kSecondUs, "CloudFront is deploying " + AddressOf(job.siteKey) + ".");
}

StepResult SiteJobSteps::CheckHealth(Job& job) {
    setup_.services.checkHealth(AddressOf(job.siteKey));
    std::string detail = "The site answers at https://" + AddressOf(job.siteKey) + "/.";
    const std::vector<std::string> left = TextArrayMember(job.progress, "left_databases");
    if (!left.empty()) {
        detail += " Its setup stopped half way before that, and left unfinished databases that "
            "can be removed by hand: " + Joined(left) + ".";
    }
    return Go(detail);
}

// --- add_domain

StepResult SiteJobSteps::SaveDomain(Job& job) {
    const AddDomainRequest request = AddDomainFromJson(job.request);
    CheckAddDomain(request, setup_.config.platformDomain);
    TenantOrThrow(*setup_.services.cloudFront, job);
    const std::vector<std::string> names = request.Names();
    InControl([&](Transaction& transaction) {
        const std::optional<TenantRow> site = Tenants(setup_.controlDatabaseHelper)
            .LookupBySiteKey(transaction, job.siteKey);
        if (!site || site->status == DbSchema::kTenantStatusProvisioning) {
            throw CannotSucceed("There's no finished site '" + job.siteKey + "'");
        }
        job.tenantId = site->id;
        TenantDomains domains(setup_.controlDatabaseHelper);
        for (const std::string& name : names) {
            std::optional<TenantDomainRow> row = domains.LookupByDomain(transaction, name);
            if (row && row->tenantId != site->id) {
                throw CannotSucceed(name + " is another site's already");
            }
            if (row && row->status != DbSchema::kDomainStatusActive &&
                row->dnsMode != request.dnsMode) {
                TableHelpers::SiteJobs(setup_.controlDatabaseHelper)
                    .ForgetDomain(transaction, row->id);
                domains.Delete(transaction, row->id);
                row.reset();
            }
            int64_t id = 0;
            if (row) {
                id = row->id;
                if (row->status != DbSchema::kDomainStatusActive) {
                    domains.SetStatus(transaction, id, DbSchema::kDomainStatusPendingDns);
                }
            } else {
                TenantDomainRow added;
                added.tenantId = site->id;
                added.domain = name;
                added.dnsMode = request.dnsMode;
                id = domains.Insert(transaction, added);
            }
            if (name == names.front()) job.domainId = id;
        }
    });
    job.progress["names"] = Json::JsonFromStringArray(names);
    return Go();
}

StepResult SiteJobSteps::CreateZone(Job& job) {
    const std::string domain = AddDomainFromJson(job.request).BareDomain();
    Aws::Route53Client& route53 = *setup_.services.route53;
    std::optional<Aws::HostedZone> zone = route53.FindHostedZone(domain);
    if (zone && zone->callerReference.rfind(kZoneReference, 0) != 0) {
        throw CannotSucceed("Route 53 has a hosted zone for " + domain +
            " that the site worker didn't make, so it won't touch it");
    }
    if (!zone) {
        zone = route53.CreateHostedZone(domain,
            std::string(kZoneReference) + std::to_string(job.id) + "-" +
                std::to_string(job.createdUs),
            "For the site " + job.siteKey);
    }
    job.progress["zone_id"] = zone->id;
    return Go();
}

StepResult SiteJobSteps::CopyRecords(Job& job) {
    const AddDomainRequest request = AddDomainFromJson(job.request);
    const std::vector<std::string> names = request.Names();
    JsonArray copied;
    JsonArray replaced;
    std::vector<Aws::RecordChange> changes;
    for (const DnsRecordSet& record :
         PublicRecords(*setup_.services.publicDns, request.BareDomain()).ReadAll()) {
        // Where the site itself will be: our own records go there.
        if (Contains(names, record.name) && IsAddress(record)) {
            replaced.push_back(Util::JsonFromDnsRecord(record));
            continue;
        }
        copied.push_back(Util::JsonFromDnsRecord(record));
        changes.push_back({Aws::RecordChange::Action::Upsert, record});
    }
    if (!changes.empty()) {
        setup_.services.route53->ChangeRecords(TextMember(job.progress, "zone_id"), changes,
            "Copied from the domain's public DNS");
    }
    job.progress["copied_records"] = copied;
    job.progress["replaced_records"] = replaced;
    return Go();
}

StepResult SiteJobSteps::ConfirmRecords(Job& job) {
    if (job.confirmedUs) {
        return Go();
    }
    const auto read = [&](std::string_view key) {
        std::vector<DnsRecordSet> records;
        for (const Json::Value& item : Json::ArrayMember(job.progress, key)) {
            records.push_back(Util::DnsRecordFromJson(item));
        }
        return records;
    };
    const std::string domain = AddDomainFromJson(job.request).BareDomain();
    const std::vector<DnsRecordSet> copied = read("copied_records");
    const std::vector<DnsRecordSet> replaced = read("replaced_records");
    std::string detail = "Check these records against " + domain + "'s DNS where it is now, add "
        "any that are missing, then confirm. Reading DNS from outside can't list everything, and "
        "the domain's email stops if one of its records is missing.\n";
    detail += copied.empty() ? "\nNo records were found." : "\nCopied:" + Described(copied);
    if (!replaced.empty()) {
        detail += "\n\nNot copied, because the site takes their place:" + Described(replaced);
    }
    if (ForbidsOurCertificates(copied)) {
        detail += "\n\nThe CAA record doesn't let Amazon make a certificate. Add one with all of "
            "its values and 0 issue \"amazon.com\".";
    }
    StepResult result;
    result.next = StepResult::Next::WhenConfirmed;
    result.detail = detail;
    return result;
}

StepResult SiteJobSteps::AddRecords(Job& job) {
    if (!job.confirmedUs) {
        throw CannotSucceed("Nobody confirmed the copied records", kStepConfirmRecords);
    }
    const std::vector<std::string> names = AddDomainFromJson(job.request).Names();
    const std::string zoneId = TextMember(job.progress, "zone_id");
    const std::string endpoint = RoutingEndpoint();
    std::vector<Aws::RecordChange> changes;
    // A CNAME can't stand beside our records. There's one only in a zone an earlier
    // job made.
    for (const DnsRecordSet& record : setup_.services.route53->ListRecords(zoneId)) {
        if (record.type == "CNAME" && Contains(names, record.name)) {
            changes.push_back({Aws::RecordChange::Action::Delete, record});
        }
    }
    for (const Json::Value& item : Json::ArrayMember(job.progress, "added_records")) {
        changes.push_back({Aws::RecordChange::Action::Upsert, Util::DnsRecordFromJson(item)});
    }
    for (const std::string& name : names) {
        for (const char* type : {"A", "AAAA"}) {
            changes.push_back({Aws::RecordChange::Action::Upsert,
                {name, type, 300, {}, endpoint, std::string(Aws::kCloudFrontAliasZone)}});
        }
        // CloudFront can't see that an alias leads to it, so this says so:
        // https://docs.aws.amazon.com/AmazonCloudFront/latest/DeveloperGuide/managed-cloudfront-certificates.html
        changes.push_back({Aws::RecordChange::Action::Upsert,
            {"_cf-challenge." + name, "TXT", 300, {Util::QuotedTxtValue(endpoint)}, "", ""}});
    }
    try {
        job.progress["change_id"] =
            setup_.services.route53->ChangeRecords(zoneId, changes, "For the site " + job.siteKey);
    } catch (const Aws::AwsError& error) {
        if (error.Code() != "InvalidChangeBatch" && error.Code() != "InvalidInput") {
            throw;
        }
        // Something about the records themselves, which only a person can put right.
        job.confirmedBy.clear();
        job.confirmedUs.reset();
        throw CannotSucceed("Route 53 refused the records: " + std::string(error.what()) +
            "\n\nTry again to go back to the list, and confirm it with the records put right.",
            kStepConfirmRecords);
    }
    return Go();
}

StepResult SiteJobSteps::ShowNameServers(Job& job) {
    if (!job.confirmedUs) {
        throw CannotSucceed("Nobody confirmed the copied records", kStepConfirmRecords);
    }
    Aws::Route53Client& route53 = *setup_.services.route53;
    // Nobody may be sent to a server that doesn't have the records yet.
    if (!route53.IsChangeLive(TextMember(job.progress, "change_id"))) {
        return Later(30 * kSecondUs, "Route 53 is spreading the new records.");
    }
    const std::string domain = AddDomainFromJson(job.request).BareDomain();
    const Aws::HostedZone zone = route53.GetHostedZone(TextMember(job.progress, "zone_id"));
    if (zone.nameServers.empty()) {
        throw std::runtime_error("Route 53 gave no name servers for " + domain);
    }
    std::string instructions = "Where " + domain +
        " is registered, replace its name servers with these, and turn DNSSEC off there first "
        "if it's on:";
    for (const std::string& server : zone.nameServers) {
        instructions += "\n" + server;
    }
    job.progress["name_servers"] = Json::JsonFromStringArray(zone.nameServers);
    job.progress["instructions"] = instructions;
    return Go();
}

StepResult SiteJobSteps::ShowRecords(Job& job) {
    const AddDomainRequest request = AddDomainFromJson(job.request);
    const std::string endpoint = RoutingEndpoint();
    const std::string bare = request.BareDomain();
    JsonArray records;
    std::string instructions = "Add these where " + bare + "'s DNS is looked after:";
    for (const std::string& name : request.Names()) {
        if (request.alone || name != bare) {
            records.push_back(RecordToAdd("CNAME", name, endpoint));
            instructions += "\nCNAME  " + name + "  " + endpoint;
            continue;
        }
        // DNS has no CNAME for a bare domain, so providers differ in what they offer.
        records.push_back(RecordToAdd("ALIAS", bare, endpoint, "alias"));
        records.push_back(RecordToAdd("TXT", "_cf-challenge." + bare, endpoint, "alias"));
        const std::string alias = "an ALIAS record (some call it ANAME or a flattened CNAME) from " +
            bare + " to " + endpoint + ", with TXT  _cf-challenge." + bare + "  " + endpoint;
        if (request.primary == kPrimaryBare) {
            instructions += "\nFor " + bare + " itself: " + alias + ".";
            continue;
        }
        records.push_back(RecordToAdd("REDIRECT", bare, "https://www." + bare, "redirect"));
        instructions += "\nFor " + bare + " itself, one of these two: a redirect to https://www." +
            bare + ", if their provider offers one; or " + alias + ".";
    }
    job.progress["records"] = records;
    job.progress["instructions"] = instructions;
    return Go();
}

StepResult SiteJobSteps::WaitDns(Job& job) {
    const AddDomainRequest request = AddDomainFromJson(job.request);
    const std::vector<std::string> names = request.Names();
    std::vector<std::string> ready;
    std::vector<std::string> notReady;
    for (const std::string& name : names) {
        const bool pointsHere = setup_.services.cloudFront
            ->VerifyDnsConfiguration(DistributionTenantName(job.siteKey), name).PointsHere();
        (pointsHere ? ready : notReady).push_back(name);
    }
    const auto finish = [&] {
        job.progress["names"] = Json::JsonFromStringArray(request.hasWebsite ? names : ready);
        job.progress["left_out"] = Json::JsonFromStringArray(notReady);
        return Go();
    };
    if (notReady.empty()) {
        return finish();
    }
    // The name that matters works. With DNS of their own, a client may have chosen a
    // redirect for the other, which never points here: it gets an hour, no more.
    if (request.dnsMode == DbSchema::kDnsModeExternal && Contains(ready, names.front())) {
        const int64_t since = Json::IntMember(job.progress, "main_ready_us");
        if (since == 0) {
            job.progress["main_ready_us"] = setup_.nowUs();
        } else if (setup_.nowUs() - since >= kHourUs) {
            return finish();
        }
    }
    return WaitForDns(job, 5 * kMinuteUs, TextMember(job.progress, "instructions") +
        "\n\nNot pointing here yet: " + Joined(notReady) + ".");
}

StepResult SiteJobSteps::RequestCertificate(Job& job) {
    const AddDomainRequest request = AddDomainFromJson(job.request);
    const std::vector<std::string> names = TextArrayMember(job.progress, "names");
    Aws::CloudFrontClient& cloudFront = *setup_.services.cloudFront;
    Aws::DistributionTenant tenant = TenantOrThrow(cloudFront, job);
    const auto certificate = cloudFront.GetManagedCertificateDetails(tenant.id);
    const std::string arn = certificate ? certificate->arn : std::string();

    // Which certificate there was before ours is saved before ours is asked for, so
    // a second run can tell that it's been asked for.
    const Json::Value* before = nullptr;
    if (!job.progress.HasChild("certificate_before", &before)) {
        const bool isPending =
            certificate && certificate->status == Aws::kCertificatePending;
        bool isOurs = isPending;
        for (const std::string& name : names) {
            isOurs = isOurs && tenant.HasDomain(name) && std::any_of(certificate->tokens.begin(), certificate->tokens.end(),
                [&](const Aws::ValidationToken& token) { return token.domain == name; });
        }
        if (isPending && !isOurs) {
            // CloudFront allows one at a time, and nothing takes a request back.
            return WaitForDns(job, 5 * kMinuteUs, "CloudFront is still busy with a certificate "
                "that was asked for before, for other names, and makes one at a time for a site. "
                "If nobody proves those names, it gives up after about 3 days, and then this goes "
                "on by itself.");
        }
        // One a cancelled job left pending for the same names will do.
        job.progress["certificate_before"] = isOurs ? std::string("none") : arn;
        return {StepResult::Next::Again, "", 0};
    }
    if (arn.empty() || arn == TextMember(job.progress, "certificate_before")) {
        // The certificate has to cover every name the site has in CloudFront. One that
        // a cancelled or failed job left there may never be proved, and would hold
        // this one up. That job puts it back if it's tried again.
        std::vector<std::string> givenUp;
        InControl([&](Transaction& transaction) {
            for (const TenantDomainRow& row : TenantDomains(setup_.controlDatabaseHelper)
                     .ListByTenant(transaction, job.tenantId.value_or(0))) {
                if (row.status == DbSchema::kDomainStatusFailed && !Contains(names, row.domain)) {
                    givenUp.push_back(row.domain);
                }
            }
        });
        tenant.domains.erase(std::remove_if(tenant.domains.begin(), tenant.domains.end(),
            [&](const Aws::TenantDomain& item) { return Contains(givenUp, item.domain); }),
            tenant.domains.end());
        for (const std::string& name : names) {
            if (!tenant.HasDomain(name)) tenant.domains.push_back({name, "", ""});
        }
        Aws::ManagedCertificateRequest wanted;
        wanted.primaryDomainName = names.front();
        wanted.validationTokenHost =
            std::string(request.hasWebsite ? Aws::kTokenHostSelf : Aws::kTokenHostCloudFront);
        cloudFront.UpdateDistributionTenant(tenant, wanted);
    }
    InControl([&](Transaction& transaction) {
        SetUnfinishedDomains(transaction, setup_.controlDatabaseHelper, job,
            DbSchema::kDomainStatusPendingCertificate, "");
    });
    return Go();
}

StepResult SiteJobSteps::WaitCertificate(Job& job) {
    const auto certificate = setup_.services.cloudFront->GetManagedCertificateDetails(
        DistributionTenantName(job.siteKey));
    if (!certificate || certificate->arn == TextMember(job.progress, "certificate_before")) {
        return WaitForDns(job, kMinuteUs, "Asking for the certificate.", kStepRequestCertificate);
    }
    std::string instructions;
    if (!certificate->tokens.empty()) {
        StringArray covered;
        JsonArray validation;
        for (const Aws::ValidationToken& token : certificate->tokens) {
            covered.push_back(token.domain);
            validation.push_back(JsonObject{{"domain", token.domain},
                {"from", token.redirectFrom}, {"to", token.redirectTo}});
            instructions += "\nhttp://" + token.redirectFrom + "  to  https://" + token.redirectTo;
        }
        job.progress["certificate_names"] = Json::JsonFromStringArray(covered);
        job.progress["validation"] = validation;
    }
    if (certificate->status == Aws::kCertificateIssued) {
        job.progress["certificate_arn"] = certificate->arn;
        return Go();
    }
    if (certificate->status != Aws::kCertificatePending) {
        job.progress.Get<JsonObject>().erase("certificate_before");
        throw CannotSucceed("The certificate for " +
            Joined(TextArrayMember(job.progress, "names")) + " wasn't issued: it's " +
            certificate->status, kStepRequestCertificate);
    }
    if (!AddDomainFromJson(job.request).hasWebsite) {
        return WaitForDns(job, kMinuteUs, "Waiting for the certificate.");
    }
    return WaitForDns(job, 5 * kMinuteUs, "Their website stays as it is until its DNS moves. To "
        "prove the domain is theirs, their current site needs a 301 redirect for each of these, "
        "or a file at the first address with what the second one shows:" + instructions);
}

StepResult SiteJobSteps::AttachCertificate(Job& job) {
    const std::string arn = TextMember(job.progress, "certificate_arn");
    const std::vector<std::string> names = TextArrayMember(job.progress, "names");
    const std::vector<std::string> covered = TextArrayMember(job.progress, "certificate_names");
    Aws::CloudFrontClient& cloudFront = *setup_.services.cloudFront;
    Aws::DistributionTenant tenant = TenantOrThrow(cloudFront, job);
    for (const std::string& name : names) {
        if (!tenant.HasDomain(name)) {
            job.progress.Get<JsonObject>().erase("certificate_before");
            throw CannotSucceed(name + " was taken off the site in CloudFront after its "
                "certificate was asked for. Try again to ask for a new one",
                kStepRequestCertificate);
        }
    }
    if (tenant.certificateArn != arn) {
        // A site has one certificate of its own, and the new one takes the old one's
        // place. A domain it doesn't cover would stop working.
        InControl([&](Transaction& transaction) {
            for (const TenantDomainRow& row : TenantDomains(setup_.controlDatabaseHelper)
                     .ListByTenant(transaction, job.tenantId.value_or(0))) {
                if (!tenant.certificateArn.empty() &&
                    row.status == DbSchema::kDomainStatusActive &&
                    row.dnsMode != DbSchema::kDnsModePlatform && !Contains(names, row.domain) &&
                    !Contains(covered, row.domain)) {
                    throw CannotSucceed("The new certificate doesn't cover " + row.domain +
                        ", which the site uses now, so it wasn't attached. Attach one that covers "
                        "every domain in CloudFront by hand");
                }
            }
        });
        tenant.certificateArn = arn;
        cloudFront.UpdateDistributionTenant(tenant);
    }
    // From here on the server answers at these names. A website that's still
    // somewhere else goes on until its DNS moves.
    InControl([&](Transaction& transaction) {
        TenantDomains domains(setup_.controlDatabaseHelper);
        for (const std::string& name : names) {
            const auto row = domains.LookupByDomain(transaction, name);
            if (row && row->tenantId == job.tenantId &&
                row->status != DbSchema::kDomainStatusActive) {
                domains.SetStatus(transaction, row->id, DbSchema::kDomainStatusActive);
            }
        }
    });
    return Go();
}

StepResult SiteJobSteps::MakePrimary(Job& job) {
    const AddDomainRequest request = AddDomainFromJson(job.request);
    const std::string primary = request.PrimaryName();
    if (!primary.empty()) {
        Tenancy::SetPrimaryDomain(setup_.controlProvider, setup_.controlDatabaseHelper,
            job.siteKey, primary, setup_.secretsAtRest);
    }
    std::string detail = "The site answers at https://" + request.Names().front() + "/.";
    const std::vector<std::string> leftOut = TextArrayMember(job.progress, "left_out");
    if (!leftOut.empty()) {
        const std::string note = Joined(leftOut) + " doesn't point here. That's right if it "
            "redirects to the site; to have it answer here, point it here and add it by itself.";
        detail += " " + note;
        InControl([&](Transaction& transaction) {
            SetUnfinishedDomains(transaction, setup_.controlDatabaseHelper, job,
                DbSchema::kDomainStatusPendingDns, note);
        });
    }
    return Go(detail);
}

// --- remove_domain

StepResult SiteJobSteps::LeaveCloudFront(Job& job) {
    const std::string domain = TextMember(job.request, "domain");
    InControl([&](Transaction& transaction) {
        const auto row = TenantDomains(setup_.controlDatabaseHelper)
            .LookupByDomain(transaction, domain);
        if (row && row->tenantId != job.tenantId) {
            throw CannotSucceed(domain + " is another site's");
        }
        if (row && row->isPrimary) {
            throw CannotSucceed(
                domain + " is the site's primary address: make another the primary first");
        }
    });
    Aws::CloudFrontClient& cloudFront = *setup_.services.cloudFront;
    auto tenant = cloudFront.GetDistributionTenant(DistributionTenantName(job.siteKey));
    if (tenant && tenant->HasDomain(domain)) {
        tenant->domains.erase(std::remove_if(tenant->domains.begin(), tenant->domains.end(),
            [&](const Aws::TenantDomain& item) { return item.domain == domain; }),
            tenant->domains.end());
        cloudFront.UpdateDistributionTenant(*tenant);
    }
    return Go();
}

StepResult SiteJobSteps::ForgetDomain(Job& job) {
    const std::string domain = TextMember(job.request, "domain");
    InControl([&](Transaction& transaction) {
        TenantDomains domains(setup_.controlDatabaseHelper);
        const auto row = domains.LookupByDomain(transaction, domain);
        if (row && row->tenantId == job.tenantId) {
            // Noted here too: a second run has no row left to read it from.
            job.progress["dns_mode"] = row->dnsMode;
            TableHelpers::SiteJobs(setup_.controlDatabaseHelper)
                .ForgetDomain(transaction, row->id);
            domains.Delete(transaction, row->id);
        }
    });
    std::string detail = domain + " isn't the site's any more.";
    const bool isWww = domain.rfind("www.", 0) == 0;
    const std::string zoneName = isWww ? domain.substr(4) : domain;
    const auto zone = setup_.services.route53->FindHostedZone(zoneName);
    if (zone && zone->callerReference.rfind(kZoneReference, 0) == 0) {
        detail += " Its hosted zone, " + zoneName + " (" + zone->id + "), is still in Route 53 "
            "and costs up to $0.50 a month. The domain's email may depend on it, so only delete "
            "it by hand, once its name servers are somewhere else.";
    }
    return Go(detail);
}

// --- suspend_site and resume_site

StepResult SiteJobSteps::SetStatus(Job& job) {
    const bool suspends = job.kind == DbSchema::kSiteJobSuspendSite;
    InControl([&](Transaction& transaction) {
        Tenants tenants(setup_.controlDatabaseHelper);
        const std::optional<TenantRow> site = tenants.LookupBySiteKey(transaction, job.siteKey);
        if (!site || site->status == DbSchema::kTenantStatusProvisioning) {
            throw CannotSucceed("There's no finished site '" + job.siteKey + "'");
        }
        tenants.SetStatus(transaction, job.siteKey,
            suspends ? DbSchema::kTenantStatusSuspended : DbSchema::kTenantStatusActive);
    });
    return Go(suspends ? "" : "The site is open again.");
}

StepResult SiteJobSteps::SwitchAddress(Job& job) {
    const bool enabled = job.kind == DbSchema::kSiteJobResumeSite;
    Aws::CloudFrontClient& cloudFront = *setup_.services.cloudFront;
    auto tenant = cloudFront.GetDistributionTenant(DistributionTenantName(job.siteKey));
    if (tenant && tenant->enabled != enabled) {
        tenant->enabled = enabled;
        cloudFront.UpdateDistributionTenant(*tenant);
    }
    return Go(enabled ? "" : "The site is suspended: nobody can open it.");
}

}  // namespace SiteJobs
