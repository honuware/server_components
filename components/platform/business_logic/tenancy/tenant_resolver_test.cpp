#include "tenant_resolver.h"

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

#include <iostream>
#include <sstream>
#include <gtest/gtest.h>

#include "tenant_context.h"
#include "db_schema/tenant_domains.h"
#include "db_schema/tenants.h"
#include "sql_util/database_access/transaction_provider.h"
#include "sql_util/table_helpers/tenants.h"
#include "sql_util/table_helpers/tenant_domains.h"
#include "test/src/util/control_tables.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/scoped_environment.h"

namespace Tenancy {
namespace {

// Wraps the test's transaction (so seeded rows are visible) while counting how
// many times a component opens a "transaction" — used to prove the resolver
// caches and only re-queries after Invalidate.
class CountingTransactionProvider : public TransactionProvider {
public:
    explicit CountingTransactionProvider(Transaction& transaction)
        : transaction_(transaction) {}

    void RunInTransaction(TransactionProvider::DatabaseFunc databaseFunc) override {
        ++count_;
        databaseFunc(transaction_);
    }

    int count() const { return count_; }

private:
    Transaction& transaction_;
    int count_ = 0;
};

TableHelpers::TenantRow MakeRow(
    std::string_view siteKey, std::string_view databaseName,
    std::string_view displayName) {
    TableHelpers::TenantRow row;
    row.siteKey = std::string(siteKey);
    row.databaseName = std::string(databaseName);
    row.displayName = std::string(displayName);
    return row;
}

TEST(TenantResolverTest, ControlDbResolvesAndCaches) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TenantResolverTest.ControlDbResolvesAndCaches",
        [&](Transaction& transaction) {
            DatabaseHelper databaseHelper = testDb.GetDatabaseHelper();
            TableHelpers::Tenants tenants(databaseHelper);
            tenants.Insert(transaction, MakeRow("site-a", "honuware_a", "Site A"));

            auto counting =
                std::make_shared<CountingTransactionProvider>(transaction);
            ControlDbTenantResolver resolver(counting, databaseHelper);

            std::optional<TenantContext> first = resolver.Resolve("site-a");
            ASSERT_TRUE(first.has_value());
            EXPECT_EQ(first->siteKey, "site-a");
            EXPECT_EQ(first->databaseName, "honuware_a");
            EXPECT_EQ(first->displayName, "Site A");
            EXPECT_EQ(first->status, std::string(DbSchema::kTenantStatusActive));
            EXPECT_EQ(first->maxConnections, 1);
            EXPECT_EQ(counting->count(), 1);

            // Second resolve is served from cache — no re-query.
            std::optional<TenantContext> second = resolver.Resolve("site-a");
            ASSERT_TRUE(second.has_value());
            EXPECT_EQ(counting->count(), 1);

            // Invalidate forces a re-query.
            resolver.Invalidate("site-a");
            std::optional<TenantContext> third = resolver.Resolve("site-a");
            ASSERT_TRUE(third.has_value());
            EXPECT_EQ(counting->count(), 2);
        });
}

TEST(TenantResolverTest, ControlDbUnknownSiteReturnsEmpty) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TenantResolverTest.ControlDbUnknownSiteReturnsEmpty",
        [&](Transaction& transaction) {
            DatabaseHelper databaseHelper = testDb.GetDatabaseHelper();
            auto provider =
                std::make_shared<CountingTransactionProvider>(transaction);
            ControlDbTenantResolver resolver(provider, databaseHelper);
            EXPECT_FALSE(resolver.Resolve("does-not-exist").has_value());
        });
}

TEST(TenantResolverTest, ControlDbSuspendedResolvesWithStatus) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TenantResolverTest.ControlDbSuspendedResolvesWithStatus",
        [&](Transaction& transaction) {
            DatabaseHelper databaseHelper = testDb.GetDatabaseHelper();
            TableHelpers::Tenants tenants(databaseHelper);
            tenants.Insert(transaction, MakeRow("site-b", "honuware_b", "Site B"));
            tenants.SetStatus(transaction, "site-b", DbSchema::kTenantStatusSuspended);

            auto provider =
                std::make_shared<CountingTransactionProvider>(transaction);
            ControlDbTenantResolver resolver(provider, databaseHelper);

            std::optional<TenantContext> resolved = resolver.Resolve("site-b");
            ASSERT_TRUE(resolved.has_value());
            EXPECT_EQ(resolved->status,
                      std::string(DbSchema::kTenantStatusSuspended));
        });
}

TEST(TenantResolverTest, ControlDbListsTheActiveSitesAsTheyAreNow) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TenantResolverTest.ControlDbLists", [&](Transaction& transaction) {
        TableHelpers::Tenants tenants(testDb.GetDatabaseHelper());
        ControlDbTenantResolver resolver(
            std::make_shared<CountingTransactionProvider>(transaction), testDb.GetDatabaseHelper());
        const size_t before = resolver.ListActive().value().size();
        tenants.Insert(transaction, MakeRow("site-c", "honuware_c", "Site C"));
        tenants.Insert(transaction, MakeRow("site-d", "honuware_d", "Site D"));
        const std::vector<TenantContext> both = resolver.ListActive().value();
        ASSERT_EQ(both.size(), before + 2);
        EXPECT_EQ(both.back().siteKey, "site-d");
        EXPECT_EQ(both.back().databaseName, "honuware_d");
        tenants.SetStatus(transaction, "site-d", DbSchema::kTenantStatusSuspended);
        EXPECT_EQ(resolver.ListActive().value().size(), before + 1);
    });
}

TEST(TenantResolverTest, AResolverThatDoesntSaySoCantListItsSites) {
    class Plain : public TenantResolver {
    public:
        std::optional<TenantContext> Resolve(std::string_view) override { return std::nullopt; }
        void Invalidate(std::string_view) override {}
        void InvalidateAll() override {}
    } resolver;
    EXPECT_FALSE(resolver.ListActive().has_value()) << "which isn't an empty list";
}

TEST(TenantResolverTest, FixedResolverListsItsOneSite) {
    TenantContext context;
    context.siteKey = "knotty";
    const std::vector<TenantContext> sites = FixedTenantResolver(context).ListActive().value();
    ASSERT_EQ(sites.size(), 1u);
    EXPECT_EQ(sites[0].siteKey, "knotty");
}

TEST(TenantResolverTest, FixedResolverServesEmptyAndOwnKeyRejectsForeign) {
    TenantContext context;
    context.tenantId = 1;
    context.siteKey = "knotty";
    context.databaseName = "knottyyoga";
    context.displayName = "Knotty Yoga";
    context.status = std::string(DbSchema::kTenantStatusActive);
    context.maxConnections = 1;
    FixedTenantResolver resolver(context);

    // Empty header (dev / single-tenant, no CloudFront) → the fixed tenant.
    std::optional<TenantContext> empty = resolver.Resolve("");
    ASSERT_TRUE(empty.has_value());
    EXPECT_EQ(empty->siteKey, "knotty");

    // Its own site key → the fixed tenant.
    std::optional<TenantContext> own = resolver.Resolve("knotty");
    ASSERT_TRUE(own.has_value());
    EXPECT_EQ(own->databaseName, "knottyyoga");

    // A contradicting site key → empty, so the edge can reject it.
    EXPECT_FALSE(resolver.Resolve("some-other-site").has_value());

    // Invalidate is a no-op; Resolve keeps working.
    resolver.Invalidate("knotty");
    resolver.InvalidateAll();
    EXPECT_TRUE(resolver.Resolve("knotty").has_value());
}

// A resolver over the test's rows, with a clock the test moves and a control
// database it can take away.
struct Lookup {
    class Provider : public TransactionProvider {
    public:
        explicit Provider(Transaction& transaction) : transaction_(transaction) {}
        void RunInTransaction(DatabaseFunc databaseFunc) override {
            ++asked;
            if (meanwhile) meanwhile();
            if (down) throw std::runtime_error("connection refused");
            databaseFunc(transaction_);
        }
        bool down = false;
        int asked = 0;
        std::function<void()> meanwhile;  // what else happens while it's asked
    private:
        Transaction& transaction_;
    };

    Lookup(Transaction& transaction, DatabaseHelper database)
        : transaction(transaction), tenants(database), domains(database),
          provider(std::make_shared<Provider>(transaction)),
          resolver(provider, database, std::chrono::seconds(30), [this] { return now; }) {
        CreateTenantDomainsTable(transaction);
        for (const char* key : {"acme", "birch"}) {
            const int64_t id =
                tenants.Insert(transaction, MakeRow(key, std::string("lookup_") + key, key));
            AddDomain(id, std::string(key) + ".example", true);
            AddDomain(id, std::string("www.") + key + ".example", false);
        }
    }
    void AddDomain(int64_t tenantId, const std::string& domain, bool primary,
        std::string_view status = DbSchema::kDomainStatusActive) {
        TableHelpers::TenantDomainRow row;
        row.tenantId = tenantId;
        row.domain = domain;
        row.isPrimary = primary;
        row.status = std::string(status);
        domains.Insert(transaction, row);
    }

    Transaction& transaction;
    TableHelpers::Tenants tenants;
    TableHelpers::TenantDomains domains;
    std::shared_ptr<Provider> provider;
    std::chrono::steady_clock::time_point now{std::chrono::hours(1)};
    ControlDbTenantResolver resolver;
};

void WithLookup(const std::function<void(Lookup&)>& body) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TenantResolverLookup", [&](Transaction& transaction) {
        Lookup lookup(transaction, testDb.GetDatabaseHelper());
        body(lookup);
    });
}

TEST(TenantResolverTest, FindsASiteByAnActiveAddressAndNamesItsPrimary) {
    WithLookup([](Lookup& lookup) {
        const auto primary = lookup.resolver.ResolveHost("acme.example");
        ASSERT_TRUE(primary.has_value());
        EXPECT_EQ(primary->context.siteKey, "acme");
        EXPECT_EQ(primary->context.databaseName, "lookup_acme");
        EXPECT_EQ(primary->primaryDomain, "acme.example");
        const auto extra = lookup.resolver.ResolveHost("www.birch.example");
        ASSERT_TRUE(extra.has_value());
        EXPECT_EQ(extra->context.siteKey, "birch");
        EXPECT_EQ(extra->primaryDomain, "birch.example");
        EXPECT_FALSE(lookup.resolver.ResolveHost("nobody.example").has_value());
        EXPECT_FALSE(lookup.resolver.ResolveHost("").has_value());
    });
}

TEST(TenantResolverTest, AnAddressThatIsNotActiveYetFindsNothingUntilItIs) {
    WithLookup([](Lookup& lookup) {
        const int64_t acme = lookup.tenants.LookupBySiteKey(lookup.transaction, "acme")->id;
        for (std::string_view status : {DbSchema::kDomainStatusPendingDns,
                 DbSchema::kDomainStatusPendingCertificate, DbSchema::kDomainStatusFailed}) {
            const std::string domain = "new-" + std::to_string(status.size()) + ".example";
            lookup.AddDomain(acme, domain, false, status);
            EXPECT_FALSE(lookup.resolver.ResolveHost(domain).has_value()) << status;
            lookup.domains.SetStatus(lookup.transaction,
                lookup.domains.LookupByDomain(lookup.transaction, domain)->id,
                DbSchema::kDomainStatusActive);
            EXPECT_TRUE(lookup.resolver.ResolveHost(domain).has_value()) << "at once";
        }
    });
}

TEST(TenantResolverTest, AChangeTakesEffectWhenTheAnswerRunsOut) {
    WithLookup([](Lookup& lookup) {
        ASSERT_EQ(lookup.resolver.Resolve("acme")->status, "active");
        ASSERT_EQ(lookup.resolver.ResolveHost("acme.example")->context.status, "active");
        lookup.tenants.SetStatus(
            lookup.transaction, "acme", DbSchema::kTenantStatusSuspended);

        lookup.now += std::chrono::seconds(29);
        EXPECT_EQ(lookup.resolver.Resolve("acme")->status, "active");
        lookup.now += std::chrono::seconds(1);
        EXPECT_EQ(lookup.resolver.Resolve("acme")->status, "suspended");
        EXPECT_EQ(lookup.resolver.ResolveHost("acme.example")->context.status, "suspended");
    });
}

TEST(TenantResolverTest, InvalidatingASiteForgetsItsAddressesToo) {
    WithLookup([](Lookup& lookup) {
        lookup.resolver.ResolveHost("acme.example");
        lookup.resolver.ResolveHost("birch.example");
        lookup.resolver.Invalidate("acme");
        const int asked = lookup.provider->asked;
        lookup.resolver.ResolveHost("birch.example");
        EXPECT_EQ(lookup.provider->asked, asked);
        lookup.resolver.ResolveHost("acme.example");
        EXPECT_EQ(lookup.provider->asked, asked + 2) << "the address, then its site";
    });
}

TEST(TenantResolverTest, AnOutageUsesTheLastAnswerForTenMoreMinutesThenNone) {
    WithLookup([](Lookup& lookup) {
        lookup.resolver.ResolveHost("acme.example");
        lookup.provider->down = true;
        lookup.now += std::chrono::seconds(31);
        EXPECT_EQ(lookup.resolver.Resolve("acme")->databaseName, "lookup_acme");
        EXPECT_EQ(lookup.resolver.ResolveHost("acme.example")->context.siteKey, "acme");
        EXPECT_THROW(lookup.resolver.Resolve("birch"), TenantLookupUnavailable);
        EXPECT_THROW(lookup.resolver.ResolveHost("birch.example"), TenantLookupUnavailable);

        lookup.now += std::chrono::minutes(10);
        EXPECT_THROW(lookup.resolver.Resolve("acme"), TenantLookupUnavailable);
        EXPECT_THROW(lookup.resolver.ResolveHost("acme.example"), TenantLookupUnavailable);
    });
}

TEST(TenantResolverTest, AnOutageIsAskedAboutNowAndThenAndEndsByItself) {
    WithLookup([](Lookup& lookup) {
        lookup.provider->down = true;
        const int before = lookup.provider->asked;
        EXPECT_THROW(lookup.resolver.Resolve("acme"), TenantLookupUnavailable);
        EXPECT_THROW(lookup.resolver.Resolve("acme"), TenantLookupUnavailable);
        EXPECT_THROW(lookup.resolver.Resolve("birch"), TenantLookupUnavailable);
        EXPECT_EQ(lookup.provider->asked, before + 1);

        lookup.provider->down = false;
        lookup.now += ControlDbTenantResolver::kRetryAfterFailure;
        EXPECT_EQ(lookup.resolver.Resolve("acme")->siteKey, "acme");
        EXPECT_EQ(lookup.resolver.Resolve("birch")->siteKey, "birch");
    });
}

// PostgreSQL refuses a parameter that isn't UTF-8. Anyone can send one, so it must
// not pass for an outage, which would hold up every other site's lookup.
TEST(TenantResolverTest, AKeyTheDatabaseWouldRefuseIsUnknownAndHoldsUpNobody) {
    WithLookup([](Lookup& lookup) {
        for (const char* key : {"\xff", "acme\xff", "\xc3"}) {
            EXPECT_FALSE(lookup.resolver.Resolve(key).has_value());
            EXPECT_FALSE(lookup.resolver.ResolveHost(key).has_value());
        }
        const std::optional<TenantContext> birch = lookup.resolver.Resolve("birch");
        ASSERT_TRUE(birch.has_value());
        EXPECT_EQ(birch->siteKey, "birch");
    });
}

// A connection can hang for longer than the wait between tries.
TEST(TenantResolverTest, TheWaitAfterAFailureStartsWhenItFailed) {
    WithLookup([](Lookup& lookup) {
        lookup.provider->down = true;
        lookup.provider->meanwhile = [&] { lookup.now += std::chrono::seconds(20); };
        EXPECT_THROW(lookup.resolver.Resolve("acme"), TenantLookupUnavailable);
        const int asked = lookup.provider->asked;
        EXPECT_THROW(lookup.resolver.Resolve("acme"), TenantLookupUnavailable);
        EXPECT_EQ(lookup.provider->asked, asked);
    });
}

TEST(TenantResolverTest, AnOutageIsLoggedOnceAMinute) {
    WithLookup([](Lookup& lookup) {
        lookup.resolver.Resolve("acme");
        lookup.provider->down = true;
        lookup.now += std::chrono::seconds(30);
        const auto warnings = [&](int tries) {
            std::ostringstream log;
            std::streambuf* const before = std::cout.rdbuf(log.rdbuf());
            for (int i = 0; i < tries; ++i) {
                lookup.resolver.Resolve("acme");
                lookup.now += ControlDbTenantResolver::kRetryAfterFailure;
            }
            std::cout.rdbuf(before);
            int count = 0;
            const std::string text = log.str();
            const std::string event = "event=control_database_unreachable using=last_answer";
            for (size_t at = text.find(event); at != std::string::npos;
                 at = text.find(event, at + 1)) {
                ++count;
            }
            return count;
        };
        EXPECT_EQ(warnings(12), 1) << "a minute of failures";
        EXPECT_EQ(warnings(1), 1) << "the next minute's";
    });
}

// Whoever invalidates a site has just changed it, so an answer read before that
// must not be kept after it.
TEST(TenantResolverTest, AnAnswerReadWhileTheSiteWasInvalidatedIsNotKept) {
    WithLookup([](Lookup& lookup) {
        lookup.provider->meanwhile = [&] { lookup.resolver.Invalidate("acme"); };
        ASSERT_EQ(lookup.resolver.Resolve("acme")->status, "active");
        lookup.provider->meanwhile = nullptr;
        lookup.tenants.SetStatus(
            lookup.transaction, "acme", DbSchema::kTenantStatusSuspended);
        EXPECT_EQ(lookup.resolver.Resolve("acme")->status, "suspended");
    });
}

TEST(TenantResolverTest, ReadsTheCacheTimeAndTakesABadOneForTheDefault) {
    const auto read = [](std::optional<std::string> value) {
        return ReadTenantCacheTime([value](const std::string& name) {
            return name == "HONUWARE_TENANT_CACHE_SECONDS" ? value : std::nullopt;
        }).count();
    };
    EXPECT_EQ(read(std::nullopt), 30);
    EXPECT_EQ(read("5"), 5);
    EXPECT_EQ(read("0"), 0);
    EXPECT_EQ(read("3600"), 3600);
    for (const char* bad : {"-1", "3601", "99999999999", "ten", "5s", " 5", "1.5"}) {
        EXPECT_EQ(read(bad), 30) << bad;
    }
}

TEST(TenantResolverTest, OnlyAnActiveSiteIsServed) {
    TenantContext context;
    EXPECT_TRUE(IsServed(context)) << "made by hand, with no status";
    context.status = "active";
    EXPECT_TRUE(IsServed(context));
    for (const char* status : {"suspended", "provisioning", "something-new"}) {
        context.status = status;
        EXPECT_FALSE(IsServed(context)) << status;
    }
}

// A server with one site opens the deployment's primary database, which
// HONUWARE_DB_NAME moves: its site must go with it, as before.
TEST(TenantResolverTest, FixedResolversSiteIsTheDeploymentsPrimaryDatabase) {
    ScopedEnvironment environment(
        {{"HONUWARE_DB_NAME", std::nullopt}, {"KNOTTYYOGA_DB_NAME", std::nullopt}});
    TenantContext context;
    context.databaseName = "app";
    EXPECT_EQ(FixedTenantResolver(context).Resolve("")->databaseName, "app");
    ScopedEnvironment::Set("HONUWARE_DB_NAME", "stream_x");
    EXPECT_EQ(FixedTenantResolver(context).Resolve("")->databaseName, "stream_x");
    EXPECT_FALSE(FixedTenantResolver(context).ResolveHost("acme.example").has_value());
}

}  // namespace
}  // namespace Tenancy
