#include "site_jobs.h"

#include <functional>
#include <string>

#include <gtest/gtest.h>

#include "sql_util/table_helpers/tenant_domains.h"
#include "sql_util/table_helpers/tenants.h"
#include "test/src/util/control_tables.h"
#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

struct Jobs {
    Transaction& transaction;
    DatabaseHelper databaseHelper;
    SiteJobs table;

    int64_t Add(std::string_view kind, const std::string& siteKey = "acme",
        std::optional<int64_t> nextRunUs = 0) {
        SiteJobRow row;
        row.kind = std::string(kind);
        row.siteKey = siteKey;
        row.step = "first";
        row.nextRunUs = nextRunUs;
        return table.Insert(transaction, row);
    }
    SiteJobRow Get(int64_t id) { return table.LookupById(transaction, id).value(); }
    // The id of the job claimed at `nowUs`, leased for 10; 0 when none is due.
    int64_t Claim(int64_t nowUs) {
        const auto job = table.Claim(transaction, nowUs, nowUs + 10);
        return job ? job->id : 0;
    }
    void Finish(int64_t id, std::string_view status, std::optional<int64_t> nextRunUs = 0) {
        SiteJobRow row = Get(id);
        row.status = std::string(status);
        row.nextRunUs = nextRunUs;
        EXPECT_TRUE(table.SaveClaimed(transaction, row));
    }
};

void WithJobs(const std::function<void(Jobs&)>& body) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SiteJobsTableTest", [&](Transaction& transaction) {
        CreateSiteJobTables(transaction);
        Jobs jobs{transaction, testDb.GetDatabaseHelper(), SiteJobs(testDb.GetDatabaseHelper())};
        body(jobs);
    });
}

TEST(SiteJobsTableTest, KeepsEverythingAJobHas) {
    WithJobs([](Jobs& jobs) {
        SiteJobRow row;
        row.kind = "add_domain";
        row.siteKey = "acme";
        row.step = "first";
        row.request = Json::JsonObject{{"domain", "acme.example"}};
        row.requestedBy = "Pat";
        const int64_t id = jobs.table.Insert(jobs.transaction, row);
        SiteJobRow saved = jobs.table.LookupForChange(jobs.transaction, id).value();
        EXPECT_EQ(saved.status, "queued");
        EXPECT_EQ(saved.request, row.request);
        EXPECT_EQ(saved.requestedBy, "Pat");
        EXPECT_FALSE(saved.tenantId || saved.domainId || saved.confirmedUs);
        EXPECT_GT(saved.createdUs, 0);
        EXPECT_TRUE(saved.IsOpen());

        saved.progress = Json::JsonObject{{"zone_id", "Z1"}};
        saved.step = "second";
        saved.status = "waiting";
        saved.detail = "It's a person's turn";
        saved.attempts = 2;
        saved.nextRunUs = std::nullopt;
        saved.confirmedBy = "Sam";
        saved.confirmedUs = 5;
        jobs.table.Save(jobs.transaction, saved);
        const SiteJobRow again = jobs.Get(id);
        EXPECT_EQ(again.progress, saved.progress);
        EXPECT_EQ(again.step, "second");
        EXPECT_EQ(again.detail, saved.detail);
        EXPECT_EQ(again.attempts, 2);
        EXPECT_FALSE(again.nextRunUs.has_value());
        EXPECT_EQ(again.confirmedUs, 5);
        EXPECT_EQ(jobs.table.ListBySite(jobs.transaction, "acme").size(), 1u);
        EXPECT_TRUE(jobs.table.ListBySite(jobs.transaction, "birch").empty());
        EXPECT_FALSE(jobs.table.LookupById(jobs.transaction, id + 1).has_value());
        saved.id = id + 1;
        EXPECT_THROW(jobs.table.Save(jobs.transaction, saved), std::runtime_error);
    });
}

TEST(SiteJobsTableTest, KeepsEventsInOrder) {
    WithJobs([](Jobs& jobs) {
        const int64_t id = jobs.Add("create_site");
        jobs.table.AddEvent(jobs.transaction, id, "first", "retrying", "Slow down");
        jobs.table.AddEvent(jobs.transaction, id, "first", "done", "");
        const auto events = jobs.table.ListEvents(jobs.transaction, id);
        ASSERT_EQ(events.size(), 2u);
        EXPECT_EQ(events[0].outcome, "retrying");
        EXPECT_EQ(events[0].message, "Slow down");
        EXPECT_EQ(events[1].step, "first");
        EXPECT_GT(events[1].createdUs, 0);
    });
}

TEST(SiteJobsTableTest, ClaimsWhatIsDueAndOnlyOnce) {
    WithJobs([](Jobs& jobs) {
        const int64_t later = jobs.Add("create_site", "birch", 500);
        const int64_t now = jobs.Add("create_site", "acme", 0);
        const int64_t person = jobs.Add("create_site", "cedar", std::nullopt);
        EXPECT_EQ(jobs.Claim(100), now);
        EXPECT_EQ(jobs.Get(now).status, "running");
        EXPECT_EQ(jobs.Get(now).leaseUntilUs, 110);
        EXPECT_EQ(jobs.Claim(100), 0) << "it's taken, and the others aren't due";
        EXPECT_EQ(jobs.Claim(500), now) << "its worker is gone";
        EXPECT_EQ(jobs.Claim(500), later);
        jobs.Finish(now, "done");
        jobs.Finish(later, "failed");
        EXPECT_EQ(jobs.Claim(100000), 0);
        EXPECT_EQ(jobs.Get(person).status, "queued");
    });
}

TEST(SiteJobsTableTest, AWorkerThatLostItsJobChangesNothing) {
    WithJobs([](Jobs& jobs) {
        jobs.Add("create_site");
        SiteJobRow lost = jobs.table.Claim(jobs.transaction, 100, 110).value();
        EXPECT_TRUE(jobs.table.RenewLease(jobs.transaction, lost, 120));
        EXPECT_EQ(lost.leaseUntilUs, 120);
        SiteJobRow taken = jobs.table.Claim(jobs.transaction, 200, 210).value();
        EXPECT_EQ(taken.id, lost.id);
        lost.step = "from the worker that was gone";
        EXPECT_FALSE(jobs.table.SaveClaimed(jobs.transaction, lost));
        EXPECT_FALSE(jobs.table.RenewLease(jobs.transaction, lost, 300));
        EXPECT_EQ(jobs.Get(lost.id).step, "first");
        taken.step = "second";
        EXPECT_TRUE(jobs.table.SaveClaimed(jobs.transaction, taken));
    });
}

TEST(SiteJobsTableTest, OneSitesJobsRunInOrder) {
    WithJobs([](Jobs& jobs) {
        const int64_t first = jobs.Add("add_domain", "acme", 50);
        const int64_t second = jobs.Add("add_domain", "acme", 0);
        const int64_t other = jobs.Add("add_domain", "birch", 0);
        EXPECT_EQ(jobs.Claim(10), other) << "acme's first isn't due, and the second waits for it";
        jobs.Finish(other, "done");
        EXPECT_EQ(jobs.Claim(50), first);
        EXPECT_EQ(jobs.Claim(50), 0);
        jobs.Finish(first, "waiting", 1000);
        EXPECT_EQ(jobs.Claim(55), 0) << "one domain at a time";

        // Suspending doesn't wait behind a client's DNS, nor behind what that holds up.
        const int64_t remove = jobs.Add("remove_domain", "acme", 0);
        const int64_t suspend = jobs.Add("suspend_site", "acme", 0);
        const int64_t resume = jobs.Add("resume_site", "acme", 0);
        EXPECT_EQ(jobs.Claim(55), suspend);
        EXPECT_EQ(jobs.Get(second).status, "queued");
        EXPECT_EQ(jobs.Claim(55), 0) << "resuming waits for it, and nothing runs beside it";
        EXPECT_EQ(jobs.Claim(1000), suspend) << "its own lease ran out; the domain still waits";
        jobs.Finish(suspend, "done");
        EXPECT_EQ(jobs.Claim(1000), resume);
        jobs.Finish(resume, "done");
        EXPECT_EQ(jobs.Claim(1000), first);
        jobs.Finish(first, "done");
        EXPECT_EQ(jobs.Claim(1000), second);
        EXPECT_EQ(jobs.Claim(1005), 0);
        jobs.Finish(second, "done");
        EXPECT_EQ(jobs.Claim(1005), remove);
    });
}

TEST(SiteJobsTableTest, ADeletedDomainLeavesItsJobs) {
    WithJobs([](Jobs& jobs) {
        TenantRow site;
        site.siteKey = "acme";
        site.databaseName = "site_jobs_acme";
        site.displayName = "Acme";
        TenantDomainRow domain;
        domain.tenantId = Tenants(jobs.databaseHelper).Insert(jobs.transaction, site);
        domain.domain = "www.acme.example";
        TenantDomains domains(jobs.databaseHelper);
        SiteJobRow row = jobs.Get(jobs.Add("add_domain"));
        row.tenantId = domain.tenantId;
        row.domainId = domains.Insert(jobs.transaction, domain);
        jobs.table.Save(jobs.transaction, row);
        EXPECT_EQ(jobs.Get(row.id).domainId, row.domainId);
        jobs.table.ForgetDomain(jobs.transaction, *row.domainId);
        domains.Delete(jobs.transaction, *row.domainId);
        EXPECT_FALSE(jobs.Get(row.id).domainId.has_value());
        EXPECT_EQ(jobs.Get(row.id).tenantId, domain.tenantId);
    });
}

}  // namespace
}  // namespace TableHelpers
