#include "site_job_worker.h"

#include <algorithm>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "business_logic/site_jobs/site_job_board.h"
#include "business_logic/tenancy/control_database.h"
#include "db_schema/config_secrets.h"
#include "db_schema/site_jobs.h"
#include "sql_util/database_access/db_and_table_operations.h"
#include "sql_util/database_access/production_transaction_provider.h"
#include "sql_util/table_helpers/tenant_domains.h"
#include "sql_util/table_helpers/tenants.h"
#include "test/src/util/global_database_test_support.h"
#include "test/src/util/scoped_environment.h"
#include "test/src/util/scratch_database.h"
#include "util/aws/aws_stand_in.h"
#include "util/json_util.h"
#include "util/secrets/secrets_at_rest.h"
#include "util/secrets/secrets_helper.h"

namespace SiteJobs {
namespace {

using Json::JsonArray;
using Json::JsonObject;
using Json::TextArrayMember;
using Json::TextMember;
using TableHelpers::SiteJobRow;

constexpr int64_t kSecondUs = 1000000;
constexpr int64_t kHourUs = 3600 * kSecondUs;
constexpr int64_t kDayUs = 24 * kHourUs;

// A worker that stops dead. Not a std::exception: nothing in the engine may catch
// it, as nothing can catch a power cut.
struct Crash {};

bool Has(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

// A platform of the test's own: a control database, AWS made up, and a clock that
// only the test moves.
struct Platform {
    Platform()
        : environment({{"HONUWARE_CONTROL_DB_NAME", controlScratch.Name()},
              {"HONUWARE_DB_NAME", "postgres"},
              {"HONUWARE_ALLOW_DESTRUCTIVE", std::nullopt},
              {"KNOTTYYOGA_ALLOW_DESTRUCTIVE", std::nullopt}}) {
        Tenancy::EnsureControlDatabase();
        controlHelper.emplace(Tenancy::MakeControlDatabaseHelper());
        control = MakeProductionTransactionProvider(*controlHelper);
    }

    // With connections of its own, like a worker in another program.
    std::unique_ptr<Worker> MakeWorker(Worker::Watcher watcher = {}) {
        DatabaseHelper helper = Tenancy::MakeControlDatabaseHelper();
        SiteServices services{aws, aws, aws, [this](const std::string& domain) {
            if (!aws->SiteIsHealthy(domain)) throw std::runtime_error(domain + " answered 503");
        }};
        SiteJobSetup setup{MakeProductionTransactionProvider(helper), helper,
            SiteJobConfig{"E1TEMPLATE", "cg_1", "clients.example", 2}, services, secretsAtRest,
            [](const std::string&) {
                return GlobalDatabaseTestSupport::GetInstance().GetDatabaseInfo();
            },
            [this](DatabaseHelper database, DbSchema::DatabaseInfo info,
                const CreateSiteRequest& request) { Seed(database, info, request); },
            [this] { return nowUs.load(); }};
        return std::make_unique<Worker>(setup, std::move(watcher));
    }

    void Seed(DatabaseHelper database, DbSchema::DatabaseInfo info,
        const CreateSiteRequest& request) {
        ++seeded;
        administrator = TextMember(request.app, "administrator");
        database.RunInTransaction("seed", [&](Transaction& transaction) {
            DbOps::CreateTable(transaction, info, DbSchema::kConfigSecretsTable);
            transaction.RunSqlStatement(
                "INSERT INTO config_secrets (name, value) VALUES ('smtp_password', 'hunter2')");
        });
        if (whileSeeding) whileSeeding();
    }

    void Board(const std::function<void(Transaction&, JobBoard&)>& work) {
        control->RunInTransaction([&](Transaction& transaction) {
            JobBoard board(*controlHelper, "clients.example");
            work(transaction, board);
        });
    }
    int64_t AskForSite() {
        CreateSiteRequest request;
        request.siteKey = "acme";
        request.displayName = "Acme Yoga";
        request.databaseName = siteScratch.Name();
        request.settings = {{"mail_sender_name", "Acme Yoga"}};
        request.app = JsonObject{{"administrator", "Pat"}};
        int64_t id = 0;
        Board([&](Transaction& transaction, JobBoard& board) {
            id = board.CreateSite(transaction, request, "Pat");
        });
        return id;
    }
    int64_t AskForDomain(const std::string& domain, std::string_view dnsMode,
        bool hasWebsite = false) {
        AddDomainRequest request;
        request.siteKey = "acme";
        request.domain = domain;
        request.dnsMode = std::string(dnsMode);
        request.hasWebsite = hasWebsite;
        int64_t id = 0;
        Board([&](Transaction& transaction, JobBoard& board) {
            id = board.AddDomain(transaction, request, "Pat");
        });
        return id;
    }
    int64_t AskToRemove(const std::string& domain) {
        int64_t id = 0;
        Board([&](Transaction& transaction, JobBoard& board) {
            id = board.RemoveDomain(transaction, "acme", domain, "Pat");
        });
        return id;
    }
    int64_t AskToSuspend() {
        int64_t id = 0;
        Board([&](Transaction& transaction, JobBoard& board) {
            id = board.SuspendSite(transaction, "acme", "Pat");
        });
        return id;
    }
    int64_t AskToResume() {
        int64_t id = 0;
        Board([&](Transaction& transaction, JobBoard& board) {
            id = board.ResumeSite(transaction, "acme", "Pat");
        });
        return id;
    }
    void Confirm(int64_t id, const std::vector<Util::DnsRecordSet>& added = {}) {
        Board([&](Transaction& transaction, JobBoard& board) {
            board.ConfirmRecords(transaction, id, "Robin", added);
        });
    }
    void Cancel(int64_t id) {
        Board([&](Transaction& transaction, JobBoard& board) {
            board.Cancel(transaction, id, "Robin");
        });
    }
    void Retry(int64_t id) {
        Board([&](Transaction& transaction, JobBoard& board) {
            board.Retry(transaction, id, "Robin");
        });
    }

    // A site that's set up, with nothing left to do.
    void MakeSite() {
        AskForSite();
        MakeWorker()->RunDue();
        ASSERT_EQ(SiteStatus(), "active");
    }

    SiteJobRow Job(int64_t id) {
        std::optional<SiteJobRow> job;
        control->RunInTransaction([&](Transaction& transaction) {
            job = TableHelpers::SiteJobs(*controlHelper).LookupById(transaction, id);
        });
        return job.value();
    }
    void Change(int64_t id, const std::function<void(SiteJobRow&)>& change) {
        SiteJobRow job = Job(id);
        change(job);
        control->RunInTransaction([&](Transaction& transaction) {
            TableHelpers::SiteJobs(*controlHelper).Save(transaction, job);
        });
    }
    // The steps a job finished, in order.
    std::vector<std::string> StepsDone(int64_t id) {
        std::vector<std::string> steps;
        control->RunInTransaction([&](Transaction& transaction) {
            for (const auto& event :
                 TableHelpers::SiteJobs(*controlHelper).ListEvents(transaction, id)) {
                if (event.outcome == DbSchema::kSiteJobEventDone) steps.push_back(event.step);
            }
        });
        return steps;
    }

    std::string ControlValue(std::string_view sql) {
        std::string value;
        control->RunInTransaction([&](Transaction& transaction) {
            value = transaction.RunSqlStatementReturningOneValue(sql);
        });
        return value;
    }
    std::string SiteStatus() {
        return ControlValue("SELECT COALESCE(MAX(status), 'none') FROM tenants");
    }
    // Every domain with its status, and a star at the primary.
    std::string Domains() {
        return ControlValue("SELECT COALESCE(string_agg(domain || ' ' || status || "
            "CASE WHEN is_primary THEN '*' ELSE '' END, ', ' ORDER BY domain), '') "
            "FROM tenant_domains");
    }
    std::string SiteSetting(const std::string& databaseName, std::string_view name) {
        std::string value;
        DatabaseHelper database = MakeNamedDatabaseHelper(databaseName);
        database.RunInTransaction("setting", [&](Transaction& transaction) {
            value = Secrets::MakeSecretsHelper(database, secretsAtRest)
                ->LookupSecret(transaction, name);
        });
        return value;
    }
    std::vector<std::string> Zone(int64_t jobId) {
        std::vector<std::string> records;
        for (const auto& record : aws->ListRecords(TextMember(Job(jobId).progress, "zone_id"))) {
            std::string text = record.type + " " + record.name + " ->";
            for (const std::string& value : record.values) text += " " + value;
            records.push_back(text + record.aliasDnsName);
        }
        std::sort(records.begin(), records.end());
        return records;
    }
    void SetMailRecords() {
        aws->SetControl("public_dns", JsonArray{
            Record("birch.example", "MX", "10 mail.birch.example."),
            Record("birch.example", "TXT", "\"v=spf1 mx -all\""),
            Record("birch.example", "A", "192.0.2.10"),
            Record("mail.birch.example", "A", "192.0.2.20"),
            Record("_dmarc.birch.example", "TXT", "\"v=DMARC1; p=none\""),
            Record("google._domainkey.birch.example", "TXT", "\"v=DKIM1; p=abc\"")});
    }
    static Json::Value Record(
        const std::string& name, const std::string& type, const std::string& value) {
        return Util::JsonFromDnsRecord({name, type, 300, {value}, "", ""});
    }

    ScratchDatabase controlScratch{"jobs_ctl"};
    ScratchDatabase siteScratch{"jobs_site"};
    ScratchDatabase secondScratch{"jobs_site_2"};  // what a second try is called
    ScopedEnvironment environment;
    std::optional<DatabaseHelper> controlHelper;
    TransactionProviderPtr control;
    std::shared_ptr<Aws::StandInAws> aws = std::make_shared<Aws::StandInAws>();
    Secrets::SecretsAtRestPtr secretsAtRest = Secrets::MakeSecretsAtRest(/*isProd=*/false);
    std::atomic<int64_t> nowUs{1000 * kDayUs};
    std::atomic<int> seeded{0};
    std::string administrator;
    std::function<void()> whileSeeding;
};

const std::string kEndpoint = "d111111abcdef8.cloudfront.net";

// --- Each kind of job, start to finish.

TEST(SiteJobWorkerTest, SetsASiteUp) {
    Platform platform;
    const int64_t id = platform.AskForSite();
    EXPECT_TRUE(platform.MakeWorker()->RunOne());
    const SiteJobRow job = platform.Job(id);
    EXPECT_EQ(job.status, "done") << job.detail;
    EXPECT_TRUE(Has(job.detail, "https://acme.clients.example/")) << job.detail;
    EXPECT_TRUE(job.tenantId.has_value());
    EXPECT_EQ(platform.StepsDone(id), StepsOf(job));
    EXPECT_EQ(platform.SiteStatus(), "active");
    EXPECT_EQ(platform.Domains(), "acme.clients.example active*");
    EXPECT_EQ(platform.administrator, "Pat");
    const std::string& database = platform.siteScratch.Name();
    EXPECT_EQ(platform.SiteSetting(database, "mail_sender_name"), "Acme Yoga");
    EXPECT_EQ(platform.SiteSetting(database, "website_address"), "acme.clients.example");

    const auto tenant = platform.aws->GetDistributionTenant("site-acme");
    ASSERT_TRUE(tenant.has_value());
    EXPECT_EQ(tenant->distributionId, "E1TEMPLATE");
    EXPECT_EQ(tenant->connectionGroupId, "cg_1");
    EXPECT_TRUE(tenant->HasDomain("acme.clients.example"));
    EXPECT_FALSE(platform.MakeWorker()->RunOne()) << "nothing is due";
}

TEST(SiteJobWorkerTest, WaitsForCloudFrontAndForTheSiteToAnswer) {
    Platform platform;
    const auto worker = platform.MakeWorker();
    const int64_t id = platform.AskForSite();
    platform.aws->SetControl("deployed", false);
    platform.aws->SetControl("site_healthy", false);
    EXPECT_EQ(worker->RunDue(), 1);
    EXPECT_EQ(platform.Job(id).status, "waiting");
    EXPECT_EQ(platform.Job(id).step, kStepWaitDeployed);
    EXPECT_EQ(worker->RunDue(), 0) << "not before it's time";
    platform.aws->SetControl("deployed", true);
    platform.nowUs += 30 * kSecondUs;
    EXPECT_EQ(worker->RunDue(), 1);
    EXPECT_EQ(platform.Job(id).status, "queued");
    EXPECT_TRUE(Has(platform.Job(id).detail, "answered 503")) << platform.Job(id).detail;
    platform.aws->SetControl("site_healthy", true);
    platform.nowUs += 60 * kSecondUs;
    EXPECT_EQ(worker->RunDue(), 1);
    EXPECT_EQ(platform.Job(id).status, "done");
}

TEST(SiteJobWorkerTest, AddsADomainOnceItsDnsPointsHere) {
    Platform platform;
    platform.MakeSite();
    const auto worker = platform.MakeWorker();
    platform.aws->SetControl("dns_ready", false);
    const int64_t id = platform.AskForDomain("birch.example", "external");
    worker->RunDue();
    SiteJobRow job = platform.Job(id);
    EXPECT_EQ(job.status, "waiting");
    EXPECT_EQ(job.step, kStepWaitDns);
    EXPECT_TRUE(Has(job.detail, "CNAME  www.birch.example  " + kEndpoint)) << job.detail;
    EXPECT_TRUE(Has(job.detail, "_cf-challenge.birch.example")) << job.detail;
    EXPECT_EQ(platform.aws->CountCalls("UpdateDistributionTenant"), 0)
        << "a certificate can't be made before DNS points here";
    EXPECT_EQ(platform.Domains(), "acme.clients.example active*, birch.example pending_dns, "
        "www.birch.example pending_dns");

    platform.aws->SetControl("dns_ready", true);
    platform.nowUs += 300 * kSecondUs;
    worker->RunDue();
    job = platform.Job(id);
    EXPECT_EQ(job.status, "done") << job.detail;
    EXPECT_EQ(platform.StepsDone(id), StepsOf(job));
    EXPECT_EQ(platform.Domains(), "acme.clients.example active, birch.example active, "
        "www.birch.example active*");
    EXPECT_EQ(platform.SiteSetting(platform.siteScratch.Name(), "website_address"),
        "www.birch.example");
    const auto tenant = platform.aws->GetDistributionTenant("site-acme");
    EXPECT_FALSE(tenant->certificateArn.empty());
    EXPECT_EQ(tenant->certificateArn, TextMember(job.progress, "certificate_arn"));
    EXPECT_EQ(platform.aws->CountCalls("CreateHostedZone"), 0);
}

// Their DNS provider may only offer a redirect for the bare domain.
TEST(SiteJobWorkerTest, ABareDomainThatRedirectsHoldsNothingUpForLong) {
    Platform platform;
    platform.MakeSite();
    const auto worker = platform.MakeWorker();
    platform.aws->SetControl("dns_ready", JsonArray{std::string("www.birch.example")});
    const int64_t id = platform.AskForDomain("birch.example", "external");
    worker->RunDue();
    EXPECT_EQ(platform.Job(id).status, "waiting");
    platform.nowUs += kHourUs;
    worker->RunDue();
    EXPECT_EQ(platform.Job(id).status, "done") << platform.Job(id).detail;
    EXPECT_TRUE(Has(platform.Job(id).detail, "birch.example doesn't point here"));
    EXPECT_EQ(platform.Domains(), "acme.clients.example active, birch.example pending_dns, "
        "www.birch.example active*");
    EXPECT_FALSE(platform.aws->GetDistributionTenant("site-acme")->HasDomain("birch.example"));
}

TEST(SiteJobWorkerTest, ADomainWithAWebsiteGetsItsCertificateBeforeItsDnsMoves) {
    Platform platform;
    platform.MakeSite();
    const auto worker = platform.MakeWorker();
    platform.aws->SetControl("dns_ready", false);
    platform.aws->SetControl("certificate", "pending-validation");
    const int64_t id = platform.AskForDomain("birch.example", "external", /*hasWebsite=*/true);
    worker->RunDue();
    SiteJobRow job = platform.Job(id);
    EXPECT_EQ(job.step, kStepWaitCertificate);
    EXPECT_TRUE(Has(job.detail, "http://www.birch.example/.well-known/pki-validation/"))
        << job.detail;
    EXPECT_EQ(platform.Domains(), "acme.clients.example active*, "
        "birch.example pending_certificate, www.birch.example pending_certificate");

    platform.aws->SetControl("certificate", "issued");
    platform.nowUs += 300 * kSecondUs;
    worker->RunDue();
    job = platform.Job(id);
    EXPECT_EQ(job.step, kStepWaitDns);
    EXPECT_EQ(job.status, "waiting");
    EXPECT_EQ(platform.Domains(), "acme.clients.example active*, birch.example active, "
        "www.birch.example active") << "ready to answer, but not the primary yet";

    platform.aws->SetControl("dns_ready", true);
    platform.nowUs += 300 * kSecondUs;
    worker->RunDue();
    EXPECT_EQ(platform.Job(id).status, "done") << platform.Job(id).detail;
    EXPECT_EQ(platform.Domains(), "acme.clients.example active, birch.example active, "
        "www.birch.example active*");
}

TEST(SiteJobWorkerTest, CopiesMailRecordsAndShowsNameServersOnlyOnceAPersonConfirms) {
    Platform platform;
    platform.MakeSite();
    platform.SetMailRecords();
    platform.aws->SetControl("dns_ready", false);
    const auto worker = platform.MakeWorker();
    const int64_t id = platform.AskForDomain("birch.example", "route53");
    worker->RunDue();
    SiteJobRow job = platform.Job(id);
    EXPECT_EQ(job.step, kStepConfirmRecords);
    EXPECT_EQ(job.status, "waiting");
    EXPECT_TRUE(Has(job.detail, "MX  birch.example  10 mail.birch.example.")) << job.detail;
    EXPECT_TRUE(Has(job.detail, "A  birch.example  192.0.2.10")) << "what isn't copied is said";
    const std::vector<std::string> copied = {"A mail.birch.example -> 192.0.2.20",
        "MX birch.example -> 10 mail.birch.example.",
        "TXT _dmarc.birch.example -> \"v=DMARC1; p=none\"",
        "TXT birch.example -> \"v=spf1 mx -all\"",
        "TXT google._domainkey.birch.example -> \"v=DKIM1; p=abc\""};
    const auto isCopied = [&] {
        const std::vector<std::string> zone = platform.Zone(id);
        for (const std::string& record : copied) {
            EXPECT_EQ(std::count(zone.begin(), zone.end(), record), 1) << record;
        }
    };
    isCopied();

    // However long nobody looks.
    platform.nowUs += 400 * kDayUs;
    EXPECT_EQ(worker->RunDue(), 0);
    const auto showsNameServers = [&] {
        const SiteJobRow now = platform.Job(id);
        return now.progress.HasChild("name_servers", nullptr) || Has(now.detail, "ns-1.") ||
            Has(TextMember(now.progress, "instructions"), "ns-1.");
    };
    EXPECT_FALSE(showsNameServers());

    // Not before Route 53 has the records everywhere, either.
    platform.aws->SetControl("change_live", false);
    platform.Confirm(id, {{"big._domainkey.birch.example", "TXT", 300, {"v=DKIM1; p=x"}, "", ""}});
    worker->RunDue();
    EXPECT_EQ(platform.Job(id).step, kStepShowNameServers);
    EXPECT_FALSE(showsNameServers());
    isCopied();
    const std::vector<std::string> zone = platform.Zone(id);
    for (const std::string& record : std::vector<std::string>{
             "A birch.example ->" + kEndpoint, "AAAA www.birch.example ->" + kEndpoint,
             "TXT big._domainkey.birch.example -> \"v=DKIM1; p=x\""}) {
        EXPECT_EQ(std::count(zone.begin(), zone.end(), record), 1) << record;
    }

    platform.aws->SetControl("change_live", true);
    platform.nowUs += 30 * kSecondUs;
    worker->RunDue();
    job = platform.Job(id);
    EXPECT_EQ(job.step, kStepWaitDns);
    EXPECT_TRUE(showsNameServers());
    EXPECT_TRUE(Has(job.detail, "ns-1.")) << job.detail;
    EXPECT_EQ(TextArrayMember(job.progress, "name_servers").size(), 4u);

    platform.aws->SetControl("dns_ready", true);
    platform.nowUs += 300 * kSecondUs;
    worker->RunDue();
    job = platform.Job(id);
    EXPECT_EQ(job.status, "done") << job.detail;
    EXPECT_EQ(platform.StepsDone(id), StepsOf(job));
    EXPECT_EQ(job.confirmedBy, "Robin");
}

// A wildcard answers only for names with no record of their own.
TEST(SiteJobWorkerTest, CopiesAHostsAddressThatIsTheSameAsTheWildcards) {
    Platform platform;
    platform.MakeSite();
    platform.aws->SetControl("public_dns", JsonArray{
        Platform::Record("*.birch.example", "A", "192.0.2.10"),
        Platform::Record("mail.birch.example", "A", "192.0.2.10"),
        Platform::Record("mail.birch.example", "TXT", "\"v=spf1 a -all\""),
        Platform::Record("birch.example", "MX", "10 mail.birch.example.")});
    const int64_t id = platform.AskForDomain("birch.example", "route53");
    platform.MakeWorker()->RunDue();
    const std::vector<std::string> zone = platform.Zone(id);
    for (const std::string& record : std::vector<std::string>{
             "A *.birch.example -> 192.0.2.10", "A mail.birch.example -> 192.0.2.10",
             "TXT mail.birch.example -> \"v=spf1 a -all\"",
             "MX birch.example -> 10 mail.birch.example."}) {
        EXPECT_EQ(std::count(zone.begin(), zone.end(), record), 1) << record;
    }
    EXPECT_EQ(zone.size(), 5u) << "its name servers, and nothing for names only the wildcard has";
    EXPECT_TRUE(Has(platform.Job(id).detail, "A  mail.birch.example  192.0.2.10"))
        << platform.Job(id).detail;
}

// Even a job that was put past the confirmation.
TEST(SiteJobWorkerTest, NoStepAfterTheConfirmationRunsWithoutIt) {
    Platform platform;
    platform.MakeSite();
    const auto worker = platform.MakeWorker();
    const int64_t id = platform.AskForDomain("birch.example", "route53");
    worker->RunDue();
    for (std::string_view step : {kStepAddRecords, kStepShowNameServers}) {
        platform.Change(id, [&](SiteJobRow& job) {
            job.step = std::string(step);
            job.status = "queued";
            job.nextRunUs = 0;
        });
        worker->RunDue();
        const SiteJobRow job = platform.Job(id);
        EXPECT_EQ(job.status, "failed") << step;
        EXPECT_EQ(job.step, kStepConfirmRecords) << "Retry goes back to the person";
        EXPECT_FALSE(job.progress.HasChild("name_servers", nullptr)) << step;
    }
    platform.Retry(id);
    worker->RunDue();
    EXPECT_EQ(platform.Job(id).status, "waiting");
    EXPECT_EQ(platform.Job(id).step, kStepConfirmRecords);
}

// Route 53 knows more reasons than we check for.
TEST(SiteJobWorkerTest, RecordsRoute53RefusesGoBackToThePerson) {
    Platform platform;
    platform.MakeSite();
    platform.aws->SetControl("dns_ready", false);
    const auto worker = platform.MakeWorker();
    const int64_t id = platform.AskForDomain("birch.example", "route53");
    worker->RunDue();
    platform.Confirm(id, {{"shop.birch.example", "A", 300, {"192.0.2.1"}, "", ""}});
    platform.aws->FailNext("ChangeRecords", 400, "InvalidChangeBatch", "Not that one");
    worker->RunDue();
    SiteJobRow job = platform.Job(id);
    EXPECT_EQ(job.status, "failed");
    EXPECT_EQ(job.step, kStepConfirmRecords);
    EXPECT_TRUE(Has(job.detail, "Not that one")) << job.detail;
    EXPECT_FALSE(job.confirmedUs.has_value());

    platform.Retry(id);
    worker->RunDue();
    EXPECT_EQ(platform.Job(id).status, "waiting") << "for the person again";
    platform.Confirm(id, {{"shop.birch.example", "A", 300, {"192.0.2.2"}, "", ""}});
    worker->RunDue();
    EXPECT_EQ(platform.Job(id).step, kStepWaitDns) << platform.Job(id).detail;
    const std::vector<std::string> zone = platform.Zone(id);
    EXPECT_EQ(std::count(zone.begin(), zone.end(), "A shop.birch.example -> 192.0.2.2"), 1);
}

TEST(SiteJobWorkerTest, LeavesAHostedZoneItDidNotMakeAlone) {
    Platform platform;
    platform.MakeSite();
    const std::string zoneId =
        platform.aws->CreateHostedZone("birch.example", "by-hand", "").id;
    const int64_t id = platform.AskForDomain("birch.example", "route53");
    platform.MakeWorker()->RunDue();
    EXPECT_EQ(platform.Job(id).status, "failed");
    EXPECT_EQ(platform.aws->CountCalls("ChangeRecords"), 0);
    EXPECT_EQ(platform.aws->ListRecords(zoneId).size(), 1u) << "just its own name servers";
}

TEST(SiteJobWorkerTest, RemovesADomainAndLeavesItsHostedZone) {
    Platform platform;
    platform.MakeSite();
    const auto worker = platform.MakeWorker();
    const int64_t added = platform.AskForDomain("birch.example", "route53");
    worker->RunDue();
    platform.Confirm(added);
    worker->RunDue();
    ASSERT_EQ(platform.Job(added).status, "done") << platform.Job(added).detail;

    const int64_t id = platform.AskToRemove("birch.example");
    worker->RunDue();
    const SiteJobRow job = platform.Job(id);
    EXPECT_EQ(job.status, "done") << job.detail;
    EXPECT_TRUE(Has(job.detail, "is still in Route 53")) << job.detail;
    EXPECT_EQ(platform.Domains(), "acme.clients.example active, www.birch.example active*");
    EXPECT_FALSE(platform.aws->GetDistributionTenant("site-acme")->HasDomain("birch.example"));
    EXPECT_TRUE(platform.aws->FindHostedZone("birch.example").has_value());
    EXPECT_EQ(platform.aws->CountCalls("DeleteHostedZone"), 0);
    EXPECT_FALSE(platform.Job(added).tenantId == std::nullopt) << "its history stays";
}

TEST(SiteJobWorkerTest, SuspendsASiteAndOpensItAgain) {
    Platform platform;
    platform.MakeSite();
    const auto worker = platform.MakeWorker();
    const int64_t suspend = platform.AskToSuspend();
    worker->RunDue();
    EXPECT_EQ(platform.Job(suspend).status, "done");
    EXPECT_EQ(platform.SiteStatus(), "suspended");
    EXPECT_FALSE(platform.aws->GetDistributionTenant("site-acme")->enabled);
    const int64_t resume = platform.AskToResume();
    worker->RunDue();
    EXPECT_EQ(platform.Job(resume).status, "done");
    EXPECT_EQ(platform.SiteStatus(), "active");
    EXPECT_TRUE(platform.aws->GetDistributionTenant("site-acme")->enabled);
}

// --- Workers that stop, and workers that meet.

// Runs a job to its end, or to a person, with workers that crash after the work of
// every step and again after saving it. Each crash leaves the job to a new worker,
// once the lease has run out.
int RunWithCrashes(Platform& platform, int64_t id) {
    int crashes = 0;
    bool crashNow = true;
    for (int i = 0; i < 100; ++i) {
        const auto worker = platform.MakeWorker([&](const std::string&, Worker::Moment moment) {
            if (moment == Worker::Moment::StepRan) {
                // Every second time, so that each step gets through.
                crashNow = !crashNow;
                if (crashNow) return;
            }
            ++crashes;
            throw Crash{};
        });
        try {
            worker->RunOne();
        } catch (const Crash&) {
        }
        const SiteJobRow job = platform.Job(id);
        if (job.status != "running" && job.status != "queued") return crashes;
        platform.nowUs += Worker::kLeaseUs + kSecondUs;
    }
    ADD_FAILURE() << "the job never ended: " << platform.Job(id).step;
    return crashes;
}

TEST(SiteJobWorkerTest, ASecondWorkerFinishesEveryStepAndMakesNothingTwice) {
    Platform platform;
    platform.SetMailRecords();
    const auto finish = [&](int64_t id) {
        int crashes = RunWithCrashes(platform, id);
        if (platform.Job(id).step == kStepConfirmRecords) {
            platform.Confirm(id);
            crashes += RunWithCrashes(platform, id);
        }
        const SiteJobRow job = platform.Job(id);
        EXPECT_EQ(job.status, "done") << job.kind << " at " << job.step << ": " << job.detail;
        EXPECT_EQ(platform.StepsDone(id), StepsOf(job)) << "each step once, in order";
        EXPECT_GE(crashes, static_cast<int>(2 * StepsOf(job).size())) << job.kind;
    };
    finish(platform.AskForSite());
    EXPECT_EQ(platform.seeded, 1);
    EXPECT_FALSE(platform.secondScratch.Exists());
    finish(platform.AskForDomain("acme.example", "external"));
    finish(platform.AskForDomain("cedar.example", "external", /*hasWebsite=*/true));
    finish(platform.AskForDomain("birch.example", "route53"));
    finish(platform.AskToRemove("acme.example"));
    finish(platform.AskToSuspend());
    finish(platform.AskToResume());

    EXPECT_EQ(platform.ControlValue("SELECT COUNT(*) FROM tenants"), "1");
    EXPECT_EQ(platform.Domains(), "acme.clients.example active, birch.example active, "
        "cedar.example active, www.acme.example active, www.birch.example active*, "
        "www.cedar.example active");
    EXPECT_EQ(platform.aws->CountCalls("CreateDistributionTenant"), 1);
    EXPECT_EQ(platform.aws->CountCalls("CreateHostedZone"), 1);
    // For each domain, asking for its certificate and attaching it. Then one each to
    // remove, suspend and resume.
    EXPECT_EQ(platform.aws->CountCalls("UpdateDistributionTenant"), 3 * 2 + 3);
    EXPECT_EQ(platform.aws->CountCalls("DeleteHostedZone"), 0);
}

// The one place where running a step again would mean removing a database.
TEST(SiteJobWorkerTest, ACrashWhileSeedingLeavesThatDatabaseAlone) {
    Platform platform;
    platform.whileSeeding = [&] {
        if (platform.seeded == 1) throw Crash{};
    };
    const int64_t id = platform.AskForSite();
    EXPECT_THROW(platform.MakeWorker()->RunOne(), Crash);
    EXPECT_EQ(platform.SiteStatus(), "provisioning");
    platform.nowUs += Worker::kLeaseUs + kSecondUs;
    EXPECT_TRUE(platform.MakeWorker()->RunOne());

    const SiteJobRow job = platform.Job(id);
    EXPECT_EQ(job.status, "done") << job.detail;
    EXPECT_TRUE(Has(job.detail, platform.siteScratch.Name())) << job.detail;
    EXPECT_EQ(platform.SiteStatus(), "active");
    EXPECT_EQ(platform.ControlValue("SELECT string_agg(database_name, ',') FROM tenants"),
        platform.secondScratch.Name());
    EXPECT_EQ(platform.SiteSetting(platform.secondScratch.Name(), "website_address"),
        "acme.clients.example");
    ASSERT_TRUE(platform.siteScratch.Exists()) << "a job never deletes a database";
    MakeNamedDatabaseHelper(platform.siteScratch.Name()).RunInTransaction("read",
        [&](Transaction& transaction) {
            EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                "SELECT COUNT(*) FROM config_secrets WHERE name = 'smtp_password'"), "1");
        });
}

TEST(SiteJobWorkerTest, ASiteWhoseRemakeStoppedKeepsItsRowAndDomains) {
    Platform platform;
    platform.whileSeeding = [&] {
        if (platform.seeded == 1) throw Crash{};
    };
    const int64_t id = platform.AskForSite();
    EXPECT_THROW(platform.MakeWorker()->RunOne(), Crash);
    // As it is when somebody finished the site, suspended it, and then remaking it
    // with force stopped half way.
    platform.control->RunInTransaction([&](Transaction& transaction) {
        transaction.RunSqlStatement("UPDATE tenants SET status_before_setup = 'suspended'");
        transaction.RunSqlStatement(
            "INSERT INTO tenant_domains (tenant_id, domain, dns_mode, status) "
            "SELECT id, 'acme.example', 'external', 'active' FROM tenants");
    });
    const std::string domains = platform.Domains();
    platform.nowUs += Worker::kLeaseUs + kSecondUs;
    EXPECT_TRUE(platform.MakeWorker()->RunOne());

    const SiteJobRow job = platform.Job(id);
    EXPECT_EQ(job.status, "failed") << job.detail;
    EXPECT_TRUE(Has(job.detail, "is being remade")) << job.detail;
    EXPECT_EQ(platform.SiteStatus(), "provisioning");
    EXPECT_EQ(platform.ControlValue("SELECT database_name FROM tenants"),
        platform.siteScratch.Name());
    EXPECT_EQ(platform.Domains(), domains);
    EXPECT_EQ(platform.seeded, 1);
}

TEST(SiteJobWorkerTest, TwoWorkersNeverRunOneJob) {
    Platform platform;
    const int64_t id = platform.AskForSite();
    const auto second = platform.MakeWorker();
    int steps = 0;
    const auto first = platform.MakeWorker([&](const std::string& step, Worker::Moment moment) {
        steps += moment == Worker::Moment::StepRan ? 1 : 0;
        if (moment == Worker::Moment::StepRan) {
            EXPECT_FALSE(second->RunOne()) << step;
        }
    });
    EXPECT_TRUE(first->RunOne());
    EXPECT_EQ(platform.Job(id).status, "done");
    EXPECT_EQ(steps, 5);

    // And at the same moment.
    const int64_t domain = platform.AskForDomain("birch.example", "external");
    std::atomic<int> ran{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < 2; ++i) {
        threads.emplace_back([&platform, &ran] { ran += platform.MakeWorker()->RunDue(); });
    }
    for (std::thread& thread : threads) thread.join();
    EXPECT_EQ(ran, 1);
    EXPECT_EQ(platform.Job(domain).status, "done") << platform.Job(domain).detail;
    EXPECT_EQ(platform.StepsDone(domain), StepsOf(platform.Job(domain)));
    EXPECT_EQ(platform.aws->CountCalls("UpdateDistributionTenant"), 2);
}

// It wasn't dead, only slow.
TEST(SiteJobWorkerTest, AWorkerThatLostItsJobStopsWithoutSavingIt) {
    Platform platform;
    const int64_t id = platform.AskForSite();
    const auto second = platform.MakeWorker();
    std::vector<std::string> stepsOfFirst;
    const auto first = platform.MakeWorker([&](const std::string& step, Worker::Moment moment) {
        if (moment != Worker::Moment::StepRan) return;
        stepsOfFirst.push_back(step);
        if (step == kStepMakeAddress) {
            platform.nowUs += Worker::kLeaseUs + kSecondUs;
            EXPECT_TRUE(second->RunOne());
            EXPECT_EQ(platform.Job(id).status, "done");
        }
    });
    EXPECT_TRUE(first->RunOne());
    EXPECT_EQ(stepsOfFirst.back(), kStepMakeAddress);
    EXPECT_EQ(platform.Job(id).status, "done");
    EXPECT_EQ(platform.StepsDone(id), StepsOf(platform.Job(id)));
    EXPECT_EQ(platform.aws->CountCalls("CreateDistributionTenant"), 1);
}

// --- What goes wrong outside.

TEST(SiteJobWorkerTest, StopsWaitingForDnsThatIsNeverReady) {
    Platform platform;  // which waits 2 days
    platform.MakeSite();
    const auto worker = platform.MakeWorker();
    platform.aws->SetControl("dns_ready", false);
    const int64_t id = platform.AskForDomain("birch.example", "external");
    const int64_t askedUs = platform.nowUs;
    int runs = 0;
    while (worker->RunOne() && platform.Job(id).status == "waiting" && runs < 200) {
        ++runs;
        platform.nowUs = platform.Job(id).nextRunUs.value();
    }
    SiteJobRow job = platform.Job(id);
    EXPECT_EQ(job.status, "failed");
    EXPECT_EQ(job.step, kStepWaitDns);
    EXPECT_GE(platform.nowUs - askedUs, 2 * kDayUs);
    EXPECT_LT(runs, 70) << "every 5 minutes for an hour, then hourly";
    EXPECT_TRUE(Has(job.detail, "in 2 days")) << job.detail;
    EXPECT_TRUE(Has(job.detail, "CNAME  www.birch.example")) << "what to do is still there";
    EXPECT_EQ(platform.Domains(), "acme.clients.example active*, birch.example failed, "
        "www.birch.example failed");
    EXPECT_FALSE(worker->RunOne());

    platform.aws->SetControl("dns_ready", true);
    platform.Retry(id);
    worker->RunDue();
    EXPECT_EQ(platform.Job(id).status, "done") << platform.Job(id).detail;
}

TEST(SiteJobWorkerTest, ARefusedPermissionFailsAtOnceAndIsSaid) {
    Platform platform;
    const auto worker = platform.MakeWorker();
    const int64_t id = platform.AskForSite();
    platform.aws->FailNext("CreateDistributionTenant", 403, "AccessDenied",
        "User is not authorized to perform cloudfront:CreateDistributionTenant");
    EXPECT_EQ(worker->RunDue(), 1);
    const SiteJobRow job = platform.Job(id);
    EXPECT_EQ(job.status, "failed");
    EXPECT_EQ(job.step, kStepMakeAddress);
    EXPECT_TRUE(Has(job.detail, "AccessDenied")) << job.detail;
    EXPECT_TRUE(Has(job.detail, "cloudfront:CreateDistributionTenant")) << job.detail;
    platform.nowUs += kDayUs;
    EXPECT_EQ(worker->RunDue(), 0) << "asking again would change nothing";

    platform.Retry(id);
    EXPECT_EQ(worker->RunDue(), 1);
    EXPECT_EQ(platform.Job(id).status, "done");
    EXPECT_EQ(platform.seeded, 1) << "from the step that failed";
}

TEST(SiteJobWorkerTest, ThrottlingIsTriedAgainAfterLongerAndLongerWaits) {
    Platform platform;
    const auto worker = platform.MakeWorker();
    const int64_t id = platform.AskForSite();
    platform.aws->FailNext("CreateDistributionTenant", 429, "ThrottlingException", "Slow down", 9);
    for (int minutes : {1, 2, 4, 8}) {
        EXPECT_EQ(worker->RunDue(), 1);
        EXPECT_EQ(platform.Job(id).status, "queued");
        EXPECT_EQ(platform.Job(id).nextRunUs, platform.nowUs + minutes * 60 * kSecondUs);
        platform.nowUs += minutes * 60 * kSecondUs - 1;
        EXPECT_EQ(worker->RunDue(), 0);
        platform.nowUs += 1;
    }
    EXPECT_EQ(worker->RunDue(), 1);
    EXPECT_EQ(platform.Job(id).status, "failed") << "the fifth in a row";

    platform.aws->FailNext("CreateDistributionTenant", 429, "ThrottlingException", "Slow down", 1);
    platform.Retry(id);
    worker->RunDue();
    EXPECT_EQ(platform.Job(id).status, "queued") << "it's allowed five again";
    platform.nowUs += 60 * kSecondUs;
    worker->RunDue();
    EXPECT_EQ(platform.Job(id).status, "done") << platform.Job(id).detail;
    EXPECT_EQ(platform.Job(id).attempts, 0);
}

// AWS did it, and its answer was lost.
TEST(SiteJobWorkerTest, AnAnswerThatWasLostMakesNothingTwice) {
    Platform platform;
    const auto worker = platform.MakeWorker();
    const int64_t site = platform.AskForSite();
    platform.aws->FailNext("CreateDistributionTenant", 500, "ServiceFailure", "Lost", 1, true);
    worker->RunDue();
    platform.nowUs += 60 * kSecondUs;
    worker->RunDue();
    EXPECT_EQ(platform.Job(site).status, "done") << platform.Job(site).detail;
    EXPECT_EQ(platform.aws->CountCalls("CreateDistributionTenant"), 1);

    const int64_t domain = platform.AskForDomain("birch.example", "route53");
    platform.aws->FailNext("CreateHostedZone", 500, "InternalFailure", "Lost", 1, true);
    worker->RunDue();
    platform.nowUs += 60 * kSecondUs;
    worker->RunDue();
    platform.aws->FailNext("UpdateDistributionTenant", 500, "ServiceFailure", "Lost", 1, true);
    platform.Confirm(domain);
    worker->RunDue();
    platform.nowUs += 60 * kSecondUs;
    worker->RunDue();
    EXPECT_EQ(platform.Job(domain).status, "done") << platform.Job(domain).detail;
    EXPECT_EQ(platform.aws->CountCalls("CreateHostedZone"), 1);
    EXPECT_EQ(platform.aws->CountCalls("UpdateDistributionTenant"), 2);
}

TEST(SiteJobWorkerTest, ACertificateThatWasRefusedCanBeAskedForAgain) {
    Platform platform;
    platform.MakeSite();
    const auto worker = platform.MakeWorker();
    platform.aws->SetControl("certificate", "validation-timed-out");
    const int64_t id = platform.AskForDomain("birch.example", "external");
    worker->RunDue();
    SiteJobRow job = platform.Job(id);
    EXPECT_EQ(job.status, "failed");
    EXPECT_EQ(job.step, kStepRequestCertificate) << "a Retry asks for a new one";
    EXPECT_TRUE(Has(job.detail, "validation-timed-out")) << job.detail;
    platform.aws->SetControl("certificate", "issued");
    platform.Retry(id);
    worker->RunDue();
    job = platform.Job(id);
    EXPECT_EQ(job.status, "done") << job.detail;
    EXPECT_EQ(platform.aws->GetDistributionTenant("site-acme")->certificateArn,
        TextMember(job.progress, "certificate_arn"));
}

// CloudFront allows one pending request per site, and a cancelled job's goes on.
TEST(SiteJobWorkerTest, ADomainWaitsForTheCertificateACancelledJobAskedFor) {
    Platform platform;
    platform.MakeSite();
    const auto worker = platform.MakeWorker();
    platform.aws->SetControl("certificate", "pending-validation");
    const int64_t typo = platform.AskForDomain("amce.example", "external", /*hasWebsite=*/true);
    worker->RunDue();
    ASSERT_EQ(platform.Job(typo).step, kStepWaitCertificate);
    platform.Cancel(typo);

    const int64_t id = platform.AskForDomain("acme.example", "external");
    worker->RunDue();
    SiteJobRow job = platform.Job(id);
    EXPECT_EQ(job.status, "waiting") << job.detail;
    EXPECT_EQ(job.step, kStepRequestCertificate);
    EXPECT_TRUE(Has(job.detail, "one at a time")) << job.detail;
    EXPECT_EQ(platform.aws->CountCalls("UpdateDistributionTenant"), 1) << "nothing refused";

    platform.aws->SetControl("certificate", "validation-timed-out");
    platform.aws->GetManagedCertificateDetails("site-acme");  // so the old one ended that way
    platform.aws->SetControl("certificate", "issued");
    platform.nowUs += 300 * kSecondUs;
    worker->RunDue();
    job = platform.Job(id);
    EXPECT_EQ(job.status, "done") << job.detail;
    EXPECT_EQ(TextArrayMember(job.progress, "certificate_names"),
        (std::vector<std::string>{"www.acme.example", "acme.example"}))
        << "the typo can't hold the new certificate up";
    const auto tenant = platform.aws->GetDistributionTenant("site-acme");
    EXPECT_FALSE(tenant->HasDomain("amce.example"));
    EXPECT_FALSE(tenant->HasDomain("www.amce.example"));
    EXPECT_TRUE(tenant->HasDomain("acme.clients.example"));
}

// Another domain's job takes a failed one's names off CloudFront.
TEST(SiteJobWorkerTest, ANameThatLeftCloudFrontIsNotCalledActive) {
    Platform platform;
    platform.MakeSite();
    const auto worker = platform.MakeWorker();
    const int64_t id = platform.AskForDomain("birch.example", "external");
    // Its certificate is asked for, and attaching it is refused.
    bool refuses = true;
    const auto refusing = platform.MakeWorker([&](const std::string& step, Worker::Moment) {
        if (step == kStepWaitCertificate && refuses) {
            refuses = false;
            platform.aws->FailNext("UpdateDistributionTenant", 403, "AccessDenied", "No");
        }
    });
    refusing->RunDue();
    ASSERT_EQ(platform.Job(id).status, "failed") << platform.Job(id).detail;
    ASSERT_EQ(platform.Job(id).step, kStepAttachCertificate);
    const int64_t other = platform.AskForDomain("cedar.example", "external");
    worker->RunDue();
    ASSERT_EQ(platform.Job(other).status, "done") << platform.Job(other).detail;

    platform.Retry(id);
    worker->RunDue();
    EXPECT_EQ(platform.Job(id).status, "failed");
    EXPECT_TRUE(Has(platform.Domains(), "www.birch.example failed")) << platform.Domains();
    platform.Retry(id);
    worker->RunDue();
    EXPECT_EQ(platform.Job(id).status, "done") << platform.Job(id).detail;
    const auto tenant = platform.aws->GetDistributionTenant("site-acme");
    for (const char* name : {"www.birch.example", "www.cedar.example"}) {
        EXPECT_TRUE(tenant->HasDomain(name)) << name;
    }
}

TEST(SiteJobWorkerTest, ACertificateThatWouldTakeADomainDownIsNotAttached) {
    Platform platform;
    platform.MakeSite();
    const auto worker = platform.MakeWorker();
    const int64_t cedar = platform.AskForDomain("cedar.example", "external");
    worker->RunDue();
    ASSERT_EQ(platform.Job(cedar).status, "done") << platform.Job(cedar).detail;
    // Somebody took its names off in CloudFront, so the next certificate leaves them out.
    auto tenant = platform.aws->GetDistributionTenant("site-acme").value();
    const std::string before = tenant.certificateArn;
    tenant.domains.resize(1);
    platform.aws->UpdateDistributionTenant(tenant, std::nullopt);

    const int64_t id = platform.AskForDomain("birch.example", "external");
    worker->RunDue();
    const SiteJobRow job = platform.Job(id);
    EXPECT_EQ(job.status, "failed");
    EXPECT_EQ(job.step, kStepAttachCertificate);
    EXPECT_TRUE(Has(job.detail, "doesn't cover")) << job.detail;
    EXPECT_TRUE(Has(job.detail, "cedar.example")) << job.detail;
    EXPECT_EQ(platform.aws->GetDistributionTenant("site-acme")->certificateArn, before);
    EXPECT_EQ(platform.Domains(), "acme.clients.example active, birch.example failed, "
        "cedar.example active, www.birch.example failed, www.cedar.example active*");
}

TEST(SiteJobWorkerTest, TakesOverTheCertificateACancelledJobLeftForTheSameNames) {
    Platform platform;
    platform.MakeSite();
    const auto worker = platform.MakeWorker();
    platform.aws->SetControl("certificate", "pending-validation");
    const int64_t first = platform.AskForDomain("birch.example", "external", /*hasWebsite=*/true);
    worker->RunDue();
    ASSERT_EQ(platform.Job(first).step, kStepWaitCertificate);
    platform.Cancel(first);
    const int64_t id = platform.AskForDomain("birch.example", "external", /*hasWebsite=*/true);
    worker->RunDue();
    EXPECT_EQ(platform.Job(id).step, kStepWaitCertificate) << platform.Job(id).detail;
    EXPECT_EQ(platform.aws->CountCalls("UpdateDistributionTenant"), 1) << "asked for once";
    platform.aws->SetControl("certificate", "issued");
    platform.nowUs += 300 * kSecondUs;
    worker->RunDue();
    EXPECT_EQ(platform.Job(id).status, "done") << platform.Job(id).detail;
    EXPECT_EQ(platform.aws->CountCalls("UpdateDistributionTenant"), 2) << "and attached";
}

TEST(SiteJobWorkerTest, SaysWhenACaaRecordForbidsOurCertificates) {
    const std::string warning = "doesn't let Amazon make a certificate";
    const std::map<std::string, bool> forbids = {{"0 issue \"letsencrypt.org\"", true},
        {"0 issue \"amazon.com\"", false}, {"0 iodef \"mailto:pat\"", false}};
    for (const auto& [value, expected] : forbids) {
        Platform platform;
        platform.MakeSite();
        platform.aws->SetControl(
            "public_dns", JsonArray{Platform::Record("birch.example", "CAA", value)});
        const int64_t id = platform.AskForDomain("birch.example", "route53");
        platform.MakeWorker()->RunDue();
        const SiteJobRow job = platform.Job(id);
        EXPECT_EQ(job.step, kStepConfirmRecords) << job.detail;
        EXPECT_EQ(Has(job.detail, warning), expected) << job.detail;
    }
}

TEST(SiteJobWorkerTest, ADomainThatFailedCanBeAddedWithTheOtherWayToLookAfterDns) {
    Platform platform;
    platform.MakeSite();
    platform.aws->SetControl("dns_ready", false);
    const auto worker = platform.MakeWorker();
    const int64_t first = platform.AskForDomain("birch.example", "external");
    worker->RunDue();
    ASSERT_TRUE(platform.Job(first).domainId.has_value());
    platform.Cancel(first);
    const int64_t id = platform.AskForDomain("birch.example", "route53");
    worker->RunDue();
    EXPECT_EQ(platform.Job(id).step, kStepConfirmRecords) << platform.Job(id).detail;
    EXPECT_EQ(platform.ControlValue("SELECT string_agg(domain || ' ' || dns_mode || ' ' || "
        "status, ', ' ORDER BY domain) FROM tenant_domains WHERE domain LIKE '%birch.example'"),
        "birch.example route53 pending_dns, www.birch.example route53 pending_dns");
    EXPECT_FALSE(platform.Job(first).domainId.has_value()) << "its history stays, without the row";
    EXPECT_TRUE(platform.Job(id).domainId.has_value());
}

// --- What's kept.

TEST(SiteJobWorkerTest, ADatabaseErrorIsKeptWithoutTheRowItQuotes) {
    Platform platform;
    platform.whileSeeding = [&] {
        MakeNamedDatabaseHelper(platform.siteScratch.Name()).RunInTransaction("refused",
            [&](Transaction& transaction) {
                transaction.RunSqlStatement(
                    "ALTER TABLE config_secrets ADD CHECK (value <> 'hunter3')");
                transaction.RunSqlStatement("INSERT INTO config_secrets (name, value) "
                    "VALUES ('stripe_secret', 'hunter3')");
            });
    };
    const int64_t id = platform.AskForSite();
    platform.MakeWorker()->RunDue();
    const SiteJobRow job = platform.Job(id);
    EXPECT_EQ(job.status, "queued");
    EXPECT_TRUE(Has(job.detail, "violates check constraint")) << job.detail;
    EXPECT_FALSE(Has(job.detail, "hunter3")) << job.detail;
    EXPECT_EQ(platform.ControlValue(
        "SELECT COUNT(*) FROM site_job_events WHERE message LIKE '%hunter3%'"), "0");
}

TEST(SiteJobWorkerTest, NoSecretIsInTheJobsOrTheLog) {
    const std::string keyId = "AKIDFORTHISTEST";
    const std::string key = "aws-secret-for-this-test";
    ScopedEnvironment credentials({{"AWS_ACCESS_KEY_ID", keyId}, {"AWS_SECRET_ACCESS_KEY", key},
        {"AWS_SESSION_TOKEN", "session-for-this-test"}});
    Platform platform;
    testing::internal::CaptureStdout();
    testing::internal::CaptureStderr();
    platform.aws->FailNext("CreateDistributionTenant", 503, "ServiceUnavailable", "Busy", 1);
    platform.AskForSite();
    const auto worker = platform.MakeWorker();
    worker->RunDue();
    platform.nowUs += 60 * kSecondUs;
    worker->RunDue();
    const int64_t domain = platform.AskForDomain("birch.example", "route53");
    worker->RunDue();
    platform.Confirm(domain);
    worker->RunDue();
    const std::string log = testing::internal::GetCapturedStdout() +
        testing::internal::GetCapturedStderr();
    ASSERT_EQ(platform.Job(domain).status, "done") << platform.Job(domain).detail;

    const std::string jobs =
        platform.ControlValue("SELECT string_agg(j::TEXT, ' ') FROM site_jobs j");
    const std::string events =
        platform.ControlValue("SELECT string_agg(e::TEXT, ' ') FROM site_job_events e");
    EXPECT_TRUE(Has(jobs, "birch.example"));
    EXPECT_TRUE(Has(events, "make_site"));
    EXPECT_TRUE(Has(log, "event=step")) << "the log was read";
    for (const std::string& secret : {keyId, key, std::string("session-for-this-test"),
             std::string("hunter2")}) {
        EXPECT_FALSE(Has(jobs, secret)) << secret;
        EXPECT_FALSE(Has(events, secret)) << secret;
        EXPECT_FALSE(Has(log, secret)) << secret;
    }
}

}  // namespace
}  // namespace SiteJobs
