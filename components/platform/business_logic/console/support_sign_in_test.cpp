#include "business_logic/console/support_sign_in.h"

#include <functional>
#include <memory>
#include <string>

#include <gtest/gtest.h>

#include "business_logic/auth/person.h"
#include "sql_util/table_helpers/people.h"
#include "sql_util/table_helpers/roles.h"
#include "sql_util/table_helpers/support_access.h"
#include "sql_util/table_helpers/tenants.h"
#include "test/src/util/apart_transaction_provider.h"
#include "test/src/util/control_tables.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/test_clock.h"

namespace Console {
namespace {

using LinkProblem = SupportLink::Problem;
using VisitProblem = SupportVisit::Problem;
constexpr int64_t kStart = 1'790'000'000'000'000;
constexpr const char* kReason = "They asked about a refund";

struct Office {
    Office(Transaction& transaction, TestDatabaseUtil& testDb)
        : txn(transaction), db(testDb.GetDatabaseHelper()),
          control{db, std::make_shared<ApartTransactionProvider>(transaction), nullptr} {
        CreateTenantDomainsTable(transaction);
        CreateConsoleTables(transaction);
        one = Site("sup-one", "active", "one.example.com");
        two = Site("sup-two", "active", "two.example.com");
        Site("sup-off", "suspended", "off.example.com");
        Site("sup-bare", "active", "");
    }
    int64_t Site(const std::string& key, const std::string& status, const std::string& domain) {
        TableHelpers::TenantRow row;
        row.siteKey = key;
        row.databaseName = key;
        row.displayName = key;
        row.status = status;
        row.maxConnections = 1;
        TableHelpers::Tenants(db).Insert(txn, row);
        const std::string id = txn.RunSqlStatementReturningOneValue(
            "SELECT id FROM tenants WHERE site_key = $1", key);
        if (!domain.empty()) {
            txn.RunSqlStatement("INSERT INTO tenant_domains (tenant_id, domain, is_primary, status) "
                "VALUES ($1::bigint, $2, TRUE, 'active')", id, domain);
        }
        return std::stoll(id);
    }
    SupportLink Link(const std::string& site, const std::string& reason = kReason,
        const std::optional<std::string>& port = std::nullopt) {
        return CreateSupportLink(control, "sup-platform", site, reason, {5, "Olive Operator"}, port);
    }
    std::string Token(const std::string& site) {
        const std::string url = Link(site).url;
        return url.substr(url.find('#') + 1);
    }

    Transaction& txn;
    DatabaseHelper db;
    Tenancy::ControlAccess control;
    int64_t one = 0;
    int64_t two = 0;
};

void WithOffice(const char* name, const std::function<void(Office&)>& test) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction(name, [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kStart);
        Office office(transaction, testDb);
        test(office);
    });
}

TEST(SupportSignInLogicTest, TheMinutesComeFromTheEnvironment) {
    const auto read = [](std::optional<std::string> value) {
        return ReadSupportTime([=](std::string_view name) {
            EXPECT_EQ(name, "HONUWARE_SUPPORT_MINUTES");
            return value;
        }).count();
    };
    EXPECT_EQ(read(std::nullopt), 60);
    EXPECT_EQ(read("1"), 1);
    EXPECT_EQ(read("480"), 480);
    for (const char* bad : {"", "0", "481", "-5", "1h", "99999"}) EXPECT_EQ(read(bad), 60) << bad;
}

TEST(SupportSignInLogicTest, TheLinkIsOnTheClientsOwnDomainWithTheTokenInItsFragment) {
    WithOffice("SupportLink", [](Office& office) {
        const SupportLink link = office.Link("sup-one");
        ASSERT_EQ(link.problem, LinkProblem::None);
        EXPECT_EQ(link.url.rfind("https://one.example.com/platform-support#", 0), 0u) << link.url;
        EXPECT_NEAR(static_cast<double>(link.expiresUs), static_cast<double>(kStart + 60'000'000), 30e6);
        const std::string token = link.url.substr(link.url.find('#') + 1);
        EXPECT_GE(token.size(), 43u);
        EXPECT_EQ(office.txn.RunSqlStatementReturningOneValue(
            "SELECT s::text FROM support_sign_ins s").find(token), std::string::npos)
            << "only its hash is kept";

        EXPECT_EQ(office.Link("sup-one", kReason, "4200").url.rfind(
            "http://one.example.com:4200/platform-support#", 0), 0u);
        EXPECT_EQ(office.Link("sup-one", kReason, "").url.rfind(
            "http://one.example.com/platform-support#", 0), 0u);
    });
}

TEST(SupportSignInLogicTest, NeedsAReasonAndAnActiveSiteWithAnAddress) {
    WithOffice("SupportLinkProblems", [](Office& office) {
        EXPECT_EQ(office.Link("sup-one", "too short").problem, LinkProblem::BadReason);
        EXPECT_EQ(office.Link("sup-one", "   123456789   ").problem, LinkProblem::BadReason);
        EXPECT_EQ(office.Link("sup-one", std::string(501, 'a')).problem, LinkProblem::BadReason);
        EXPECT_EQ(office.Link("sup-one", std::string(500, 'a')).problem, LinkProblem::None);
        EXPECT_EQ(office.Link("sup-one", "1234567890").problem, LinkProblem::None);
        EXPECT_EQ(office.Link("sup-none").problem, LinkProblem::UnknownSite);
        EXPECT_EQ(office.Link("sup-off").problem, LinkProblem::UnknownSite);
        EXPECT_EQ(office.Link("sup-platform").problem, LinkProblem::PlatformSite);
        EXPECT_EQ(office.Link("sup-bare").problem, LinkProblem::NoAddress);
        EXPECT_TRUE(office.Link("sup-bare").url.empty());
    });
}

TEST(SupportSignInLogicTest, ATokenWorksOnceInItsMinuteOnItsOwnSite) {
    WithOffice("SupportToken", [](Office& office) {
        const std::string token = office.Token("sup-one");
        const SupportVisit visit =
            UseSupportToken(office.control, office.one, token, std::chrono::minutes(60));
        ASSERT_EQ(visit.problem, VisitProblem::None);
        EXPECT_EQ(visit.lifetimeUs, 3600LL * 1'000'000);
        EXPECT_EQ(visit.operatorName, "Olive Operator");
        EXPECT_EQ(visit.reason, kReason);
        const SupportVisit again = UseSupportToken(office.control, office.one, token);
        EXPECT_EQ(again.problem, VisitProblem::Used);
        EXPECT_TRUE(again.sessionToken.empty());

        // On another site it's nothing, and it's used up.
        const std::string stolen = office.Token("sup-one");
        EXPECT_EQ(UseSupportToken(office.control, office.two, stolen).problem, VisitProblem::Unknown);
        EXPECT_EQ(UseSupportToken(office.control, office.one, stolen).problem, VisitProblem::Used);
        EXPECT_EQ(UseSupportToken(office.control, office.two, stolen).problem, VisitProblem::Unknown);

        const std::string late = office.Token("sup-one");
        {
            ScopedTestClock later(office.txn, kStart + 90'000'000);
            EXPECT_EQ(UseSupportToken(office.control, office.one, late).problem,
                VisitProblem::Expired);
        }
        EXPECT_EQ(UseSupportToken(office.control, office.one, late).problem, VisitProblem::Used);
        EXPECT_EQ(UseSupportToken(office.control, office.one, "nonsense").problem,
            VisitProblem::Unknown);
        EXPECT_EQ(office.txn.RunSqlStatementReturningOneValue("SELECT COUNT(*) FROM support_events"),
            "1") << "only the visit that happened";
    });
}

TEST(SupportSignInLogicTest, TheSessionIsTheSupportPersonsWithTheAdministratorRole) {
    WithOffice("SupportSession", [](Office& office) {
        SupportVisit visit =
            UseSupportToken(office.control, office.one, office.Token("sup-one"));
        office.txn.RunSqlStatement("SAVEPOINT no_role");
        office.txn.RunSqlStatement("DELETE FROM role_assignments");
        office.txn.RunSqlStatement("UPDATE roles SET name = 'other' WHERE name = 'admin'");
        EXPECT_THROW(OpenSupportSession(office.txn, office.db, visit, "", ""), std::runtime_error);
        office.txn.RunSqlStatement("ROLLBACK TO SAVEPOINT no_role");

        if (office.txn.RunSqlStatementReturningOneValue(
                "SELECT COUNT(*) FROM roles WHERE name = 'admin'") == "0") {
            TableHelpers::Roles(office.db).AddRole(office.txn, "admin", "Administrator");
        }
        OpenSupportSession(office.txn, office.db, visit, "10.0.0.1", "Browser");
        int64_t person = 0;
        ASSERT_TRUE(Auth::PersonHelper(office.db).LookupPersonIdBySessionToken(
            office.txn, visit.sessionToken, person));
        EXPECT_TRUE(TableHelpers::People(office.db).IsSupportPerson(office.txn, person));
        const std::string id = std::to_string(person);
        EXPECT_EQ(office.txn.RunSqlStatementReturningOneValue(
            "SELECT detail_json LIKE '%Olive Operator%' AND detail_json LIKE '%refund%' "
            "AND kind = 'support_session_started' FROM auth_events WHERE person_id = $1::bigint", id),
            "t");

        // A second visit is the same one person, with the role once.
        visit = UseSupportToken(office.control, office.one, office.Token("sup-one"));
        OpenSupportSession(office.txn, office.db, visit, "", "");
        EXPECT_EQ(office.txn.RunSqlStatementReturningOneValue(
            "SELECT COUNT(*) FROM sessions WHERE person_id = $1::bigint", id), "2");
        EXPECT_EQ(office.txn.RunSqlStatementReturningOneValue(
            "SELECT COUNT(*) FROM role_assignments WHERE person_id = $1::bigint", id), "1");
    });
}

TEST(SupportSignInLogicTest, WhoeverHadTheAddressBeforeTheFirstVisitIsSignedOut) {
    WithOffice("SupportAddressTaken", [](Office& office) {
        if (office.txn.RunSqlStatementReturningOneValue(
                "SELECT COUNT(*) FROM roles WHERE name = 'admin'") == "0") {
            TableHelpers::Roles(office.db).AddRole(office.txn, "admin", "Administrator");
        }
        const std::string before = "11111111-2222-4333-8444-555555555555";
        const std::string id = office.txn.RunSqlStatementReturningOneValue(
            "INSERT INTO people (email, first_name, last_name, password_hash) "
            "VALUES ($1, 'Desk', 'Person', 'known') RETURNING id", TableHelpers::kSupportPersonEmail);
        office.txn.RunSqlStatement("INSERT INTO sessions (person_id, uuid, expires_at) "
            "VALUES ($1::bigint, $2::uuid, now_us() + 60000000)", id, before);

        const auto visit = [&] {
            const SupportVisit made =
                UseSupportToken(office.control, office.one, office.Token("sup-one"));
            OpenSupportSession(office.txn, office.db, made, "", "");
            return made.sessionToken;
        };
        const auto personOf = [&](const std::string& session) {
            return office.txn.RunSqlStatementReturningOneValue(
                "SELECT COALESCE(MAX(person_id)::text, '') FROM sessions WHERE uuid = $1::uuid",
                session);
        };
        ASSERT_EQ(personOf(before), id);
        const std::string first = visit();
        EXPECT_EQ(personOf(before), "");
        EXPECT_EQ(personOf(first), id);
        // Another operator's visit ends nobody's.
        const std::string second = visit();
        EXPECT_EQ(personOf(first), id);
        EXPECT_EQ(personOf(second), id);
    });
}

TEST(SupportSignInLogicTest, SigningOutIsRecordedOnceAndOnlyForThatSitesVisit) {
    WithOffice("SupportEnded", [](Office& office) {
        const SupportVisit visit =
            UseSupportToken(office.control, office.one, office.Token("sup-one"));
        TableHelpers::SupportAccess access;
        RecordSupportEnded(office.control, office.two, visit.sessionToken);
        RecordSupportEnded(office.control, office.one, "someone-elses");
        ASSERT_EQ(access.ListVisits(office.txn, office.one).size(), 1u);
        EXPECT_FALSE(access.ListVisits(office.txn, office.one)[0].signedOut);
        EXPECT_EQ(access.ListVisits(office.txn, office.one)[0].endedUs, visit.untilUs);

        RecordSupportEnded(office.control, office.one, visit.sessionToken);
        RecordSupportEnded(office.control, office.one, visit.sessionToken);
        const auto visits = access.ListVisits(office.txn, office.one);
        ASSERT_EQ(visits.size(), 1u);
        EXPECT_TRUE(visits[0].signedOut);
        EXPECT_LT(visits[0].endedUs, visit.untilUs);
        EXPECT_EQ(visits[0].operatorName, "Olive Operator");
    });
}

}  // namespace
}  // namespace Console
