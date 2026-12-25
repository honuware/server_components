#include "site_job_board.h"

#include <functional>
#include <stdexcept>

#include <gtest/gtest.h>

#include "business_logic/site_jobs/site_job_steps.h"
#include "db_schema/site_jobs.h"
#include "db_schema/tenants.h"
#include "sql_util/table_helpers/tenant_domains.h"
#include "sql_util/table_helpers/tenants.h"
#include "test/src/util/control_tables.h"
#include "test/src/util/database_test_helper.h"

namespace SiteJobs {
namespace {

// A board on the test's own transaction, with one finished site: "acme".
struct Board {
    Board(Transaction& testTransaction, DatabaseHelper databaseHelper)
        : transaction(testTransaction), board(databaseHelper, "clients.example"),
          jobs(databaseHelper), tenants(databaseHelper), domains(databaseHelper) {
        acme = AddSite("acme", DbSchema::kTenantStatusActive);
        domains.SetPrimary(
            transaction, AddDomainRow(acme, "acme.clients.example", "platform", "active"));
    }

    int64_t AddSite(const std::string& siteKey, std::string_view status) {
        TableHelpers::TenantRow site;
        site.siteKey = siteKey;
        site.databaseName = "site_job_board_" + siteKey;
        site.displayName = siteKey;
        site.status = std::string(status);
        tenants.Insert(transaction, site);
        return tenants.LookupBySiteKey(transaction, siteKey)->id;
    }
    int64_t AddDomainRow(int64_t tenantId, const std::string& domain, const std::string& dnsMode,
        const std::string& status) {
        TableHelpers::TenantDomainRow row;
        row.tenantId = tenantId;
        row.domain = domain;
        row.dnsMode = dnsMode;
        const int64_t id = domains.Insert(transaction, row);
        domains.SetStatus(transaction, id, status);
        return id;
    }
    std::string DomainStatus(const std::string& domain) {
        return domains.LookupByDomain(transaction, domain)->status;
    }
    int64_t AddDomain(const std::string& domain, const std::string& dnsMode = "external") {
        AddDomainRequest request;
        request.siteKey = "acme";
        request.domain = domain;
        request.dnsMode = dnsMode;
        return board.AddDomain(transaction, request, "Pat");
    }
    TableHelpers::SiteJobRow Job(int64_t id) { return jobs.LookupById(transaction, id).value(); }
    void Change(int64_t id, const std::function<void(TableHelpers::SiteJobRow&)>& change) {
        TableHelpers::SiteJobRow job = Job(id);
        change(job);
        jobs.Save(transaction, job);
    }

    Transaction& transaction;
    JobBoard board;
    TableHelpers::SiteJobs jobs;
    TableHelpers::Tenants tenants;
    TableHelpers::TenantDomains domains;
    int64_t acme = 0;
};

void WithBoard(const std::function<void(Board&)>& body) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SiteJobBoardTest", [&](Transaction& transaction) {
        CreateSiteJobTables(transaction);
        Board board(transaction, testDb.GetDatabaseHelper());
        body(board);
    });
}

TEST(SiteJobBoardTest, ANewSiteIsAskedForOnce) {
    WithBoard([](Board& board) {
        CreateSiteRequest request;
        request.siteKey = "birch";
        request.displayName = "Birch";
        const int64_t id = board.board.CreateSite(board.transaction, request, "Pat");
        const auto job = board.Job(id);
        EXPECT_EQ(job.kind, "create_site");
        EXPECT_EQ(job.step, kStepCheckRequest);
        EXPECT_EQ(job.status, "queued");
        EXPECT_EQ(job.requestedBy, "Pat");
        EXPECT_FALSE(job.tenantId.has_value());
        const auto events = board.jobs.ListEvents(board.transaction, id);
        ASSERT_EQ(events.size(), 1u);
        EXPECT_EQ(events[0].outcome, "person");

        EXPECT_THROW(board.board.CreateSite(board.transaction, request, "Pat"),
            std::runtime_error) << "it's being set up already";
        request.siteKey = "acme";
        EXPECT_THROW(board.board.CreateSite(board.transaction, request, "Pat"),
            std::runtime_error) << "the key is taken";
        request.siteKey = "www";
        EXPECT_THROW(board.board.CreateSite(board.transaction, request, "Pat"),
            std::invalid_argument);
    });
}

TEST(SiteJobBoardTest, ADomainIsAddedOnceToAFinishedSite) {
    WithBoard([](Board& board) {
        const auto job = board.Job(board.AddDomain("acme.example"));
        EXPECT_EQ(job.tenantId, board.acme);
        EXPECT_EQ(job.step, kStepSaveDomain);
        EXPECT_THROW(board.AddDomain("www.acme.example"), std::runtime_error)
            << "the same two names";

        const int64_t birch = board.AddSite("birch", DbSchema::kTenantStatusProvisioning);
        board.AddDomainRow(birch, "www.birch.example", "external", "pending_dns");
        EXPECT_THROW(board.AddDomain("birch.example"), std::runtime_error) << "another site's";
        board.AddDomainRow(board.acme, "old.example", "external", "active");
        EXPECT_THROW(board.AddDomain("old.example"), std::runtime_error) << "it's there already";

        AddDomainRequest request;
        request.domain = "new.example";
        for (const char* siteKey : {"birch", "nobody"}) {
            request.siteKey = siteKey;
            EXPECT_THROW(board.board.AddDomain(board.transaction, request, "Pat"),
                std::runtime_error) << siteKey;
        }
    });
}

TEST(SiteJobBoardTest, ThePrimaryAndThePlatformsAddressStay) {
    WithBoard([](Board& board) {
        const auto remove = [&](std::string_view domain) {
            return board.board.RemoveDomain(board.transaction, "acme", domain, "Pat");
        };
        EXPECT_THROW(remove("acme.clients.example"), std::runtime_error) << "it's the primary";
        board.domains.SetPrimary(board.transaction,
            board.AddDomainRow(board.acme, "acme.example", "external", "active"));
        EXPECT_THROW(remove("acme.example"), std::runtime_error) << "now this one is";
        EXPECT_THROW(remove("acme.clients.example"), std::runtime_error) << "the platform's own";
        EXPECT_THROW(remove("nobody.example"), std::runtime_error);

        board.AddDomainRow(board.acme, "old.example", "external", "active");
        EXPECT_EQ(board.Job(remove("old.example")).step, kStepLeaveCloudFront);
        EXPECT_THROW(remove("old.example"), std::runtime_error) << "asked for already";
    });
}

TEST(SiteJobBoardTest, SuspendsAndResumesAFinishedSite) {
    WithBoard([](Board& board) {
        EXPECT_EQ(board.Job(board.board.SuspendSite(board.transaction, "acme", "Pat")).step,
            kStepSetStatus) << "the server stops answering first";
        EXPECT_EQ(board.Job(board.board.ResumeSite(board.transaction, "acme", "Pat")).step,
            kStepSwitchAddress) << "the address works first";
        EXPECT_THROW(board.board.SuspendSite(board.transaction, "nobody", "Pat"),
            std::runtime_error);
        EXPECT_THROW(board.board.ResumeSite(board.transaction, "nobody", "Pat"),
            std::runtime_error);
    });
}

TEST(SiteJobBoardTest, OnlyAFailedJobIsTriedAgain) {
    WithBoard([](Board& board) {
        const int64_t id = board.AddDomain("acme.example");
        EXPECT_THROW(board.board.Retry(board.transaction, id, "Pat"), std::runtime_error);
        EXPECT_THROW(board.board.Retry(board.transaction, id + 1000, "Pat"), std::runtime_error);
        board.AddDomainRow(board.acme, "www.acme.example", "external", "failed");
        board.Change(id, [](auto& job) {
            job.status = "failed";
            job.step = std::string(kStepWaitDns);
            job.attempts = 5;
            job.detail = "why";
            job.progress["waiting"]["wait_dns"] = 7;
        });
        board.board.Retry(board.transaction, id, "Robin");
        const auto job = board.Job(id);
        EXPECT_EQ(job.status, "queued");
        EXPECT_EQ(job.step, kStepWaitDns) << "from where it failed";
        EXPECT_EQ(job.attempts, 0);
        EXPECT_EQ(job.detail, "");
        EXPECT_EQ(job.progress["waiting"].ToString(), Json::Value(Json::JsonObject{}).ToString())
            << "its wait starts over";
        EXPECT_EQ(board.DomainStatus("www.acme.example"), "pending_dns");
        EXPECT_EQ(board.jobs.ListEvents(board.transaction, id).back().message,
            "Tried again by Robin");
    });
}

TEST(SiteJobBoardTest, AFailedJobLeavesWhatWasAskedForSinceAlone) {
    WithBoard([](Board& board) {
        const auto retry = [&](int64_t id) { board.board.Retry(board.transaction, id, "Pat"); };
        const auto fail = [&](int64_t id) {
            board.Change(id, [](auto& job) {
                job.status = "failed";
                job.step = std::string(kStepWaitDns);
            });
        };
        const int64_t old = board.AddDomain("acme.example");
        fail(old);
        for (const char* name : {"acme.example", "www.acme.example"}) {
            board.AddDomainRow(board.acme, name, "external", "pending_dns");
        }
        const int64_t newer = board.AddDomain("acme.example");
        EXPECT_THROW(retry(old), std::runtime_error) << "two open jobs for one domain";
        EXPECT_EQ(board.Job(old).status, "failed");
        board.board.Cancel(board.transaction, old, "Pat");
        EXPECT_EQ(board.Job(old).status, "cancelled");
        EXPECT_EQ(board.DomainStatus("acme.example"), "pending_dns") << "the newer job's";
        EXPECT_EQ(board.DomainStatus("www.acme.example"), "pending_dns");

        // A removal that was cancelled before it did anything changes nothing.
        fail(newer);
        const int64_t removal =
            board.board.RemoveDomain(board.transaction, "acme", "acme.example", "Pat");
        EXPECT_THROW(retry(newer), std::runtime_error);
        board.board.Cancel(board.transaction, removal, "Pat");
        EXPECT_NO_THROW(retry(newer));

        // One that was done does, whichever of the two names it took.
        fail(newer);
        const int64_t removed =
            board.board.RemoveDomain(board.transaction, "acme", "www.acme.example", "Pat");
        board.Change(removed, [](auto& job) { job.status = "done"; });
        EXPECT_THROW(retry(newer), std::runtime_error);

        const int64_t other = board.AddDomain("birch.example");
        board.AddDomain("cedar.example");
        fail(other);
        EXPECT_NO_THROW(retry(other)) << "a job for another domain is nothing to it";
    });
}

TEST(SiteJobBoardTest, CancelsAJobThatIsNotRunning) {
    WithBoard([](Board& board) {
        const int64_t id = board.AddDomain("acme.example");
        board.AddDomainRow(board.acme, "www.acme.example", "external", "pending_dns");
        board.Change(id, [](auto& job) { job.status = "running"; });
        EXPECT_THROW(board.board.Cancel(board.transaction, id, "Pat"), std::runtime_error);
        board.Change(id, [](auto& job) { job.status = "waiting"; });
        board.board.Cancel(board.transaction, id, "Pat");
        EXPECT_EQ(board.Job(id).status, "cancelled");
        EXPECT_EQ(board.DomainStatus("www.acme.example"), "failed");
        EXPECT_THROW(board.board.Cancel(board.transaction, id, "Pat"), std::runtime_error);
        EXPECT_NO_THROW(board.AddDomain("acme.example")) << "it can be asked for again";
    });
}

TEST(SiteJobBoardTest, APersonConfirmsTheCopiedRecordsAndAddsWhatIsMissing) {
    WithBoard([](Board& board) {
        const int64_t id = board.AddDomain("acme.example", "route53");
        const auto confirm = [&](const std::vector<Util::DnsRecordSet>& added,
                                 std::string_view by) {
            board.board.ConfirmRecords(board.transaction, id, by, added);
        };
        EXPECT_THROW(confirm({}, "Pat"), std::runtime_error) << "nothing was copied yet";
        board.Change(id, [](auto& job) {
            job.step = std::string(kStepConfirmRecords);
            job.status = "waiting";
            job.nextRunUs = std::nullopt;
            job.progress["copied_records"] = Json::JsonArray{
                Util::JsonFromDnsRecord({"mail.acme.example", "A", 300, {"192.0.2.20"}, "", ""}),
                Util::JsonFromDnsRecord(
                    {"blog.acme.example", "CNAME", 300, {"host.example."}, "", ""})};
        });
        EXPECT_THROW(confirm({}, ""), std::invalid_argument) << "somebody has to";
        const std::vector<Util::DnsRecordSet> wrong = {
            {"other.example", "TXT", 300, {"x"}, "", ""},
            {"notacme.example", "TXT", 300, {"x"}, "", ""},
            {"acme.example", "NS", 300, {"ns1.example"}, "", ""},
            {"acme.example", "SOA", 300, {"x"}, "", ""},
            {"acme.example", "MX", 300, {}, "", ""},
            {"www.acme.example", "CNAME", 300, {"elsewhere.example"}, "", ""},
            {"acme.example", "A", 300, {"192.0.2.1"}, "", ""},
            // What Route 53 would refuse, once nobody can change it any more.
            {"mail.acme.example", "CNAME", 300, {"mail.host.example."}, "", ""},
            {"blog.acme.example", "TXT", 300, {"x"}, "", ""},
            {"acme.example", "MX", 300, {"mail.host.example."}, "", ""},
            {"acme.example", "MX", 300, {"10 a.example.", "10 a.example."}, "", ""},
            {"shop.acme.example", "A", 300, {"shop.example"}, "", ""},
            {"shop.acme.example", "CNAME", 300, {"a.example", "b.example"}, "", ""},
            {"shop.acme.example", "A", -1, {"192.0.2.1"}, "", ""},
            {"*.acme.example", "NS", 300, {"ns1.example"}, "", ""},
            {"_cf-challenge.www.acme.example", "TXT", 300, {"x"}, "", ""}};
        for (const Util::DnsRecordSet& record : wrong) {
            EXPECT_THROW(confirm({record}, "Pat"), std::invalid_argument)
                << record.type << " " << record.name;
        }
        const Util::DnsRecordSet shop{"shop.acme.example", "A", 300, {"192.0.2.1"}, "", ""};
        const Util::DnsRecordSet shopName{"shop.acme.example", "CNAME", 300, {"a.example"}, "", ""};
        EXPECT_THROW(confirm({shop, shop}, "Pat"), std::invalid_argument) << "the same one twice";
        EXPECT_THROW(confirm({shop, shopName}, "Pat"), std::invalid_argument);
        EXPECT_FALSE(board.Job(id).confirmedUs.has_value()) << "a refusal confirms nothing";

        confirm({{"big._domainkey.acme.example", "TXT", 300, {"v=DKIM1; p=abc"}, "", ""},
                    {"mail.acme.example", "A", 300, {"192.0.2.21"}, "", ""},
                    {"acme.example", "MX", 300, {"10 mail.example."}, "", ""}}, "Pat");
        const auto job = board.Job(id);
        EXPECT_EQ(job.confirmedBy, "Pat");
        EXPECT_TRUE(job.confirmedUs.has_value());
        EXPECT_EQ(job.nextRunUs, 0) << "a worker takes it at once";
        const Json::JsonArray added = job.progress["added_records"].Get<Json::JsonArray>();
        ASSERT_EQ(added.size(), 3u) << "one in place of a copied one too";
        EXPECT_EQ(Util::DnsRecordFromJson(added[0]).values,
            std::vector<std::string>{"\"v=DKIM1; p=abc\""});
    });
}

}  // namespace
}  // namespace SiteJobs
