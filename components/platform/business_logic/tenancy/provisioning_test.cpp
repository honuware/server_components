#include "provisioning.h"

#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

#include "business_logic/migration/migration_runner.h"
#include "business_logic/tenancy/control_database.h"
#include "db_schema/config_secrets.h"
#include "db_schema/schema_migrations.h"
#include "db_schema/tenant_domains.h"
#include "db_schema/tenants.h"
#include "sql_util/database_access/db_and_table_operations.h"
#include "sql_util/database_access/production_transaction_provider.h"
#include "sql_util/database_access/transaction.h"
#include "sql_util/stored_procedures/now_us.h"
#include "sql_util/table_helpers/tenant_domains.h"
#include "sql_util/table_helpers/tenants.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/scoped_environment.h"
#include "test/src/util/scratch_database.h"
#include "test/src/util/test_transaction_provider.h"
#include "util/secrets/secrets_at_rest.h"
#include "util/secrets/secrets_helper.h"

namespace Tenancy {
namespace {

TableHelpers::TenantRow MakeRow(
    const std::string& siteKey, const std::string& dbName,
    const std::string& status = std::string(DbSchema::kTenantStatusActive)) {
    TableHelpers::TenantRow row;
    row.siteKey = siteKey;
    row.databaseName = dbName;
    row.displayName = siteKey;
    row.status = status;
    row.maxConnections = 1;
    return row;
}

// --- ProvisionTenant: the duplicate-site-key guard throws BEFORE any physical op.

TEST(ProvisioningTest, ProvisionTenantDuplicateSiteKeyThrowsBeforeCreate) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction(
        "ProvisionTenantDuplicateSiteKeyThrows", [&](Transaction& transaction) {
            TransactionProviderPtr provider =
                MakeTestTransactionProvider(transaction);
            DatabaseHelper db = testDb.GetDatabaseHelper();

            // A tenant with this site key already exists.
            TableHelpers::Tenants tenants(db);
            tenants.Insert(transaction, MakeRow("acme", "tenant_acme"));

            TenantSpec spec;
            spec.siteKey = "acme";           // collides
            spec.databaseName = "tenant_acme_2";
            spec.displayName = "Acme";

            bool createPopulateCalled = false;
            CreatePopulateFn createPopulate =
                [&](DatabaseHelper, DbSchema::DatabaseInfo) {
                    createPopulateCalled = true;
                };

            EXPECT_THROW(
                ProvisionTenant(provider, db, spec, testDb.GetDatabaseInfo(),
                                createPopulate, /*force=*/false),
                std::runtime_error);
            // The throw happened before the create-populate step (and before any
            // physical CREATE DATABASE).
            EXPECT_FALSE(createPopulateCalled);
        });
}

// --- The physical path: a control database and a site's database of the test's own.

struct Deployment {
    Deployment()
        : environment({{"HONUWARE_CONTROL_DB_NAME", controlScratch.Name()},
              // Every step has to reach the database it names in spite of this.
              {"HONUWARE_DB_NAME", "postgres"},
              {"HONUWARE_ALLOW_DESTRUCTIVE", std::nullopt},
              {"KNOTTYYOGA_ALLOW_DESTRUCTIVE", std::nullopt}}) {
        EnsureControlDatabase();
        controlHelper.emplace(MakeControlDatabaseHelper());
        control = MakeProductionTransactionProvider(*controlHelper);
        spec.siteKey = "acme";
        spec.databaseName = siteScratch.Name();
        spec.displayName = "Acme";
        spec.secretsAtRest = secretsAtRest;
    }

    ProvisionTenantResult Provision(bool force = false) {
        return ProvisionTenant(control, *controlHelper, spec,
            GlobalDatabaseTestSupport::GetInstance().GetDatabaseInfo(),
            [this](DatabaseHelper database, DbSchema::DatabaseInfo info) {
                ++seeded;
                database.RunInTransaction("seed", [&](Transaction& transaction) {
                    DbOps::CreateTable(transaction, info, DbSchema::kConfigSecretsTable);
                    transaction.RunSqlStatement(
                        "INSERT INTO config_secrets (name, value) "
                        "VALUES ('website_address', 'seed.example'), ('kept', 'from the seed')");
                });
                statusWhileSeeding = Row()->status;
                if (failSeed) throw std::runtime_error("the seed failed");
            }, force);
    }
    // A database somebody made by hand, with something in it to lose.
    void MakeSiteDatabase(bool withSecrets) {
        siteScratch.Create();
        MakeNamedDatabaseHelper(siteScratch.Name()).RunInTransaction("live",
            [&](Transaction& transaction) {
                if (withSecrets) {
                    DbOps::CreateTable(transaction,
                        GlobalDatabaseTestSupport::GetInstance().GetDatabaseInfo(),
                        DbSchema::kConfigSecretsTable);
                }
                transaction.RunSqlStatement("CREATE TABLE precious (id BIGINT)");
            });
    }
    bool IsPrecious() {
        return siteScratch.Exists() &&
            SiteValue("SELECT to_regclass('precious') IS NOT NULL") == "t";
    }
    std::string SiteValue(std::string_view sql) {
        std::string value;
        MakeNamedDatabaseHelper(siteScratch.Name()).RunInTransaction("read",
            [&](Transaction& transaction) {
                value = transaction.RunSqlStatementReturningOneValue(sql);
            });
        return value;
    }
    std::string Setting(std::string_view name) {
        std::string value;
        DatabaseHelper database = MakeNamedDatabaseHelper(siteScratch.Name());
        database.RunInTransaction("setting", [&](Transaction& transaction) {
            value = Secrets::MakeSecretsHelper(database, secretsAtRest)
                ->LookupSecret(transaction, name);
        });
        return value;
    }
    void InControl(const std::function<void(Transaction&, TableHelpers::Tenants&,
        TableHelpers::TenantDomains&)>& work) {
        control->RunInTransaction([&](Transaction& transaction) {
            TableHelpers::Tenants tenants(*controlHelper);
            TableHelpers::TenantDomains domains(*controlHelper);
            work(transaction, tenants, domains);
        });
    }
    std::optional<TableHelpers::TenantRow> Row(const std::string& siteKey = "acme") {
        std::optional<TableHelpers::TenantRow> row;
        InControl([&](Transaction& transaction, auto& tenants, auto&) {
            row = tenants.LookupBySiteKey(transaction, siteKey);
        });
        return row;
    }
    void SetStatus(std::string_view status) {
        InControl([&](Transaction& transaction, auto& tenants, auto&) {
            tenants.SetStatus(transaction, "acme", status);
        });
    }
    void AddDomain(const std::string& domain, bool primary) {
        InControl([&](Transaction& transaction, auto& tenants, auto& domains) {
            TableHelpers::TenantDomainRow row;
            row.tenantId = tenants.LookupBySiteKey(transaction, "acme")->id;
            row.domain = domain;
            row.isPrimary = primary;
            row.status = std::string(DbSchema::kDomainStatusActive);
            domains.Insert(transaction, row);
        });
    }
    // Each domain with its status, the primary's marked.
    std::vector<std::string> DomainStates() {
        std::vector<std::string> states;
        for (const TableHelpers::TenantDomainRow& row : Domains()) {
            states.push_back(row.domain + " " + row.status + (row.isPrimary ? " primary" : ""));
        }
        return states;
    }
    std::vector<TableHelpers::TenantDomainRow> Domains() {
        std::vector<TableHelpers::TenantDomainRow> rows;
        InControl([&](Transaction& transaction, auto& tenants, auto& domains) {
            rows = domains.ListByTenant(
                transaction, tenants.LookupBySiteKey(transaction, "acme")->id);
        });
        return rows;
    }

    ScratchDatabase controlScratch{"prov_ctl"};
    ScratchDatabase siteScratch{"prov_site"};
    ScopedEnvironment environment;
    std::optional<DatabaseHelper> controlHelper;
    TransactionProviderPtr control;
    Secrets::SecretsAtRestPtr secretsAtRest = Secrets::MakeSecretsAtRest(/*isProd=*/false);
    TenantSpec spec;
    bool failSeed = false;
    int seeded = 0;
    std::string statusWhileSeeding;
};

FirstDomain ActivePrimaryDomain(const std::string& domain) {
    FirstDomain first;
    first.domain = domain;
    first.dnsMode = std::string(DbSchema::kDnsModePlatform);
    first.status = std::string(DbSchema::kDomainStatusActive);
    first.isPrimary = true;
    return first;
}

TEST(ProvisioningTest, SetsUpASiteWithItsDomainAndItsSettings) {
    Deployment deployment;
    deployment.spec.maxConnections = 3;
    deployment.spec.firstDomain = ActivePrimaryDomain("acme.platform.example");
    deployment.spec.settings = {{"mail_sender_name", "Acme Yoga"}};
    const ProvisionTenantResult result = deployment.Provision();

    EXPECT_TRUE(result.created);
    EXPECT_EQ(deployment.statusWhileSeeding, "provisioning");
    ASSERT_TRUE(deployment.Row().has_value());
    EXPECT_EQ(deployment.Row()->id, result.tenantId);
    EXPECT_EQ(deployment.Row()->status, "active");
    EXPECT_EQ(deployment.Row()->maxConnections, 3);
    const auto domains = deployment.Domains();
    ASSERT_EQ(domains.size(), 1u);
    EXPECT_EQ(domains[0].domain, "acme.platform.example");
    EXPECT_EQ(domains[0].dnsMode, "platform");
    EXPECT_TRUE(domains[0].isPrimary);

    EXPECT_EQ(deployment.Setting("mail_sender_name"), "Acme Yoga");
    EXPECT_EQ(deployment.Setting("website_address"), "acme.platform.example")
        << "over the seed's";
    EXPECT_EQ(deployment.Setting("website_address_login"), "https://acme.platform.example/");
    EXPECT_EQ(deployment.Setting("kept"), "from the seed");
    EXPECT_NE(deployment.SiteValue(
        "SELECT value FROM config_secrets WHERE name = 'mail_sender_name'"), "Acme Yoga")
        << "encrypted at rest";
}

TEST(ProvisioningTest, ASetupThatFailedWhileSeedingCanBeRunAgain) {
    Deployment deployment;
    deployment.spec.firstDomain = ActivePrimaryDomain("wrong.example");
    deployment.failSeed = true;
    EXPECT_THROW(deployment.Provision(), std::runtime_error);
    ASSERT_TRUE(deployment.Row().has_value());
    EXPECT_EQ(deployment.Row()->status, "provisioning");
    deployment.InControl([&](Transaction& transaction, auto& tenants, auto&) {
        EXPECT_TRUE(tenants.ListActive(transaction).empty());
    });
    const int64_t id = deployment.Row()->id;

    deployment.failSeed = false;
    deployment.spec.displayName = "Acme Again";
    deployment.spec.maxConnections = 5;
    deployment.spec.firstDomain = ActivePrimaryDomain("acme.example");
    const ProvisionTenantResult result = deployment.Provision();
    EXPECT_TRUE(result.created);
    EXPECT_EQ(result.tenantId, id);
    EXPECT_EQ(deployment.Row()->status, "active");
    EXPECT_EQ(deployment.Row()->displayName, "Acme Again");
    EXPECT_EQ(deployment.Row()->maxConnections, 5);
    ASSERT_EQ(deployment.Domains().size(), 1u);
    EXPECT_EQ(deployment.Domains()[0].domain, "acme.example");
    EXPECT_EQ(deployment.seeded, 2);
    EXPECT_EQ(deployment.Setting("kept"), "from the seed");
}

TEST(ProvisioningTest, NeverRemovesADatabaseThatIsNotAnUnfinishedSites) {
    Deployment deployment;
    deployment.MakeSiteDatabase(/*withSecrets=*/true);
    const auto refusal = [&](bool force) {
        try {
            deployment.Provision(force);
        } catch (const std::exception& e) {
            return std::string(e.what());
        }
        return std::string("not refused");
    };
    // No row names it.
    EXPECT_NE(refusal(false).find(deployment.siteScratch.Name()), std::string::npos);
    EXPECT_FALSE(deployment.Row().has_value()) << "or the next run would remove it";
    EXPECT_NE(refusal(true).find("HONUWARE_ALLOW_DESTRUCTIVE"), std::string::npos);
    EXPECT_FALSE(deployment.Row().has_value());

    // Registered as a live site, then suspended.
    RegisterExistingTenant(deployment.control, *deployment.controlHelper, deployment.spec);
    for (std::string_view status :
         {DbSchema::kTenantStatusActive, DbSchema::kTenantStatusSuspended}) {
        deployment.SetStatus(status);
        EXPECT_NE(refusal(false).find(deployment.siteScratch.Name()), std::string::npos);
        EXPECT_NE(refusal(true).find("HONUWARE_ALLOW_DESTRUCTIVE"), std::string::npos);
        EXPECT_EQ(deployment.Row()->status, status);
    }

    // Another site's, even with everything allowed.
    ScopedEnvironment::Set("HONUWARE_ALLOW_DESTRUCTIVE", "1");
    deployment.spec.siteKey = "birch";
    EXPECT_NE(refusal(true).find("acme"), std::string::npos);
    EXPECT_FALSE(deployment.Row("birch").has_value());

    EXPECT_TRUE(deployment.IsPrecious());
    EXPECT_EQ(deployment.seeded, 0);
}

TEST(ProvisioningTest, AnUnfinishedSiteNamesOnlyItsOwnDatabase) {
    Deployment deployment;
    deployment.failSeed = true;
    EXPECT_THROW(deployment.Provision(), std::runtime_error);
    deployment.failSeed = false;
    deployment.spec.databaseName += "_2";
    EXPECT_THROW(deployment.Provision(), std::runtime_error) << "the same key, another database";
    deployment.spec.databaseName = deployment.siteScratch.Name();
    deployment.spec.siteKey = "birch";
    EXPECT_THROW(deployment.Provision(), std::runtime_error) << "another key, the same database";
    deployment.spec.databaseName = deployment.controlScratch.Name();
    EXPECT_THROW(deployment.Provision(/*force=*/true), std::invalid_argument);
    EXPECT_EQ(deployment.seeded, 1);
}

TEST(ProvisioningTest, ForceRemakesASiteAndKeepsItsRow) {
    Deployment deployment;
    deployment.spec.firstDomain = ActivePrimaryDomain("acme.example");
    deployment.spec.firstDomain->status = std::string(DbSchema::kDomainStatusPendingDns);
    deployment.spec.firstDomain->isPrimary = false;
    const int64_t id = deployment.Provision().tenantId;
    deployment.SetStatus(DbSchema::kTenantStatusSuspended);
    deployment.spec.firstDomain = ActivePrimaryDomain("acme.example");
    ScopedEnvironment::Set("HONUWARE_ALLOW_DESTRUCTIVE", "1");
    const ProvisionTenantResult result = deployment.Provision(/*force=*/true);
    EXPECT_EQ(result.tenantId, id);
    EXPECT_FALSE(result.created);
    EXPECT_EQ(deployment.Row()->status, "suspended");
    EXPECT_EQ(deployment.seeded, 2);
    const auto domains = deployment.Domains();
    ASSERT_EQ(domains.size(), 1u) << "the domain it had, brought up to date";
    EXPECT_EQ(domains[0].status, "active");
    EXPECT_TRUE(domains[0].isPrimary);
}

// The database is somebody else's and in use. A row left behind would have the
// next run, without force, remove it.
TEST(ProvisioningTest, ANewSiteWhoseDatabaseCouldNotBeMadeLeavesNothingBehind) {
    Deployment deployment;
    deployment.MakeSiteDatabase(/*withSecrets=*/true);
    deployment.spec.firstDomain = ActivePrimaryDomain("acme.example");
    ScopedEnvironment::Set("HONUWARE_ALLOW_DESTRUCTIVE", "1");
    DatabaseHelper inUse = MakeNamedDatabaseHelper(deployment.siteScratch.Name());
    EXPECT_ANY_THROW(deployment.Provision(/*force=*/true));
    EXPECT_FALSE(deployment.Row().has_value());
    deployment.InControl([&](Transaction& transaction, auto&, auto& domains) {
        EXPECT_FALSE(domains.LookupByDomain(transaction, "acme.example").has_value());
    });
    EXPECT_TRUE(deployment.IsPrecious());
    EXPECT_EQ(deployment.seeded, 0);
}

// The database is in use, so PostgreSQL refuses to remove it. A row left
// 'provisioning' would have the next run, without force, remove a live site's.
TEST(ProvisioningTest, AForcedSetupThatCouldNotStartLeavesTheSiteAsItWas) {
    Deployment deployment;
    deployment.Provision();
    ScopedEnvironment::Set("HONUWARE_ALLOW_DESTRUCTIVE", "1");
    DatabaseHelper inUse = MakeNamedDatabaseHelper(deployment.siteScratch.Name());
    EXPECT_ANY_THROW(deployment.Provision(/*force=*/true));
    EXPECT_EQ(deployment.Row()->status, "active");
    EXPECT_EQ(deployment.Setting("kept"), "from the seed");
}

TEST(ProvisioningTest, AForcedSetupThatCouldNotStartLeavesTheSitesDomainsAsTheyWere) {
    Deployment deployment;
    deployment.spec.firstDomain = ActivePrimaryDomain("www.acme.example");
    deployment.Provision();
    const std::vector<std::string> before = deployment.DomainStates();
    ScopedEnvironment::Set("HONUWARE_ALLOW_DESTRUCTIVE", "1");
    DatabaseHelper inUse = MakeNamedDatabaseHelper(deployment.siteScratch.Name());

    deployment.spec.firstDomain = ActivePrimaryDomain("acme.platform.example");
    EXPECT_ANY_THROW(deployment.Provision(/*force=*/true));
    EXPECT_EQ(deployment.DomainStates(), before) << "a new primary";

    deployment.spec.firstDomain = FirstDomain{};
    deployment.spec.firstDomain->domain = "www.acme.example";
    EXPECT_ANY_THROW(deployment.Provision(/*force=*/true));
    EXPECT_EQ(deployment.DomainStates(), before) << "the one it has, as pending_dns";
    EXPECT_EQ(deployment.Setting("website_address"), "www.acme.example");
}

// The site is still the one it was: its domains and status aren't the spec's.
TEST(ProvisioningTest, AForcedSetupThatFailedWhileSeedingCanBeRunAgainLikeTheFirstTime) {
    for (std::string_view status :
         {DbSchema::kTenantStatusSuspended, DbSchema::kTenantStatusActive}) {
        Deployment deployment;
        deployment.spec.firstDomain = ActivePrimaryDomain("acme.example");
        const int64_t id = deployment.Provision().tenantId;
        deployment.AddDomain("www.acme.example", /*primary=*/false);
        deployment.SetStatus(status);
        const std::vector<std::string> before = deployment.DomainStates();
        ScopedEnvironment::Set("HONUWARE_ALLOW_DESTRUCTIVE", "1");

        deployment.spec.displayName = "Not Acme";
        deployment.failSeed = true;
        for (int i = 0; i < 2; ++i) {
            EXPECT_THROW(deployment.Provision(/*force=*/true), std::runtime_error);
            EXPECT_EQ(deployment.Row()->status, "provisioning") << "nobody is served from it";
        }
        deployment.failSeed = false;
        const ProvisionTenantResult result = deployment.Provision(/*force=*/true);
        EXPECT_FALSE(result.created);
        EXPECT_EQ(result.tenantId, id);
        EXPECT_EQ(deployment.Row()->status, status);
        EXPECT_EQ(deployment.Row()->displayName, "Acme");
        EXPECT_EQ(deployment.DomainStates(), before);
        EXPECT_EQ(deployment.Setting("website_address"), "acme.example");
    }
}

// Visitors are sent to the primary it kept, so its cookies must be for that one.
TEST(ProvisioningTest, ForceGivesTheNewDatabaseTheAddressOfThePrimaryTheSiteKept) {
    Deployment deployment;
    deployment.spec.firstDomain = ActivePrimaryDomain("acme.example");
    deployment.Provision();
    ScopedEnvironment::Set("HONUWARE_ALLOW_DESTRUCTIVE", "1");
    const auto expectAddress = [&](const std::string& domain) {
        EXPECT_EQ(deployment.Setting("website_address"), domain);
        EXPECT_EQ(deployment.Setting("website_address_login"), "https://" + domain + "/");
    };

    deployment.spec.firstDomain.reset();
    deployment.Provision(/*force=*/true);
    expectAddress("acme.example");

    deployment.spec.firstDomain = FirstDomain{};
    deployment.spec.firstDomain->domain = "soon.acme.example";
    deployment.Provision(/*force=*/true);
    expectAddress("acme.example");

    deployment.spec.firstDomain = ActivePrimaryDomain("new.acme.example");
    deployment.Provision(/*force=*/true);
    expectAddress("new.acme.example");

    // Without the key it couldn't be written, so nothing is started.
    deployment.spec.firstDomain.reset();
    deployment.spec.secretsAtRest = nullptr;
    const int seeded = deployment.seeded;
    EXPECT_THROW(deployment.Provision(/*force=*/true), std::invalid_argument);
    EXPECT_EQ(deployment.seeded, seeded);
    EXPECT_EQ(deployment.Row()->status, "active");
}

TEST(ProvisioningTest, RefusesASetupThatIsRunningElsewhere) {
    Deployment deployment;
    DatabaseHelper other = MakeNoDatabaseHelper();
    other.RunInTransaction("other", [&](Transaction& transaction) {
        transaction.RunSqlStatementReturningStringTable("SELECT pg_advisory_lock(hashtext($1))",
            "honuware_provision:" + deployment.spec.databaseName);
    });
    EXPECT_THROW(deployment.Provision(), std::runtime_error);
    EXPECT_FALSE(deployment.Row().has_value());
}

TEST(ProvisioningTest, KnowsWhichKeysANewSiteMayHave) {
    for (const std::string& key : {std::string("a"), std::string("acme-2"), std::string("2nd"),
             std::string("by-hosts"), std::string(63, 'a')}) {
        EXPECT_TRUE(IsAllowedSiteKey(key)) << key;
    }
    for (const std::string& key : {std::string(), std::string("by-host"), std::string("-acme"),
             std::string("Acme"), std::string("acme_2"), std::string("acme.example"),
             std::string("acme\n"), std::string(64, 'a')}) {
        EXPECT_FALSE(IsAllowedSiteKey(key)) << key;
    }
}

TEST(ProvisioningTest, RefusesASpecThatCouldNeverWorkBeforeAnyChange) {
    Deployment deployment;
    const TenantSpec good = deployment.spec;
    const auto refused = [&](const std::function<void(TenantSpec&)>& spoil) {
        deployment.spec = good;
        spoil(deployment.spec);
        EXPECT_THROW(deployment.Provision(), std::invalid_argument);
    };
    refused([](TenantSpec& spec) { spec.siteKey = "by-host"; });
    refused([](TenantSpec& spec) { spec.siteKey = "Acme"; });
    refused([](TenantSpec& spec) { spec.databaseName = ""; });
    refused([](TenantSpec& spec) { spec.databaseName = "Acme"; });
    refused([](TenantSpec& spec) { spec.databaseName = "2acme"; });
    refused([](TenantSpec& spec) { spec.databaseName = "acme; SELECT 1"; });
    refused([](TenantSpec& spec) { spec.firstDomain = ActivePrimaryDomain("https://x.example"); });
    refused([](TenantSpec& spec) {
        spec.firstDomain = ActivePrimaryDomain("x.example");
        spec.firstDomain->status = "pending_dns";
    });
    refused([](TenantSpec& spec) {
        spec.settings = {{"a", "b"}};
        spec.secretsAtRest = nullptr;
    });
    EXPECT_FALSE(deployment.siteScratch.Exists());
    EXPECT_EQ(deployment.seeded, 0);
}

// --- RegisterExistingTenant

TEST(ProvisioningTest, RegistersALiveDatabaseWithoutTouchingIt) {
    Deployment deployment;
    deployment.MakeSiteDatabase(/*withSecrets=*/true);
    deployment.spec.maxConnections = 4;
    deployment.spec.firstDomain = ActivePrimaryDomain("acme.example");
    const int64_t id =
        RegisterExistingTenant(deployment.control, *deployment.controlHelper, deployment.spec);
    EXPECT_EQ(deployment.Row()->id, id);
    EXPECT_EQ(deployment.Row()->status, "active");
    EXPECT_EQ(deployment.Row()->maxConnections, 4);
    ASSERT_EQ(deployment.Domains().size(), 1u);
    EXPECT_TRUE(deployment.Domains()[0].isPrimary);
    EXPECT_TRUE(deployment.IsPrecious());
    EXPECT_EQ(deployment.SiteValue("SELECT COUNT(*) FROM config_secrets"), "0");
}

TEST(ProvisioningTest, RegisteringIsRefusedWhenItCouldNotBeASiteOrIsOneAlready) {
    Deployment deployment;
    const TenantSpec good = deployment.spec;
    const auto registerIt = [&] {
        return RegisterExistingTenant(
            deployment.control, *deployment.controlHelper, deployment.spec);
    };
    EXPECT_THROW(registerIt(), std::runtime_error) << "no such database";
    EXPECT_FALSE(deployment.siteScratch.Exists()) << "and it isn't made";
    deployment.MakeSiteDatabase(/*withSecrets=*/false);
    EXPECT_THROW(registerIt(), std::runtime_error) << "no config_secrets";
    MakeNamedDatabaseHelper(good.databaseName).RunInTransaction("secrets",
        [](Transaction& transaction) {
            transaction.RunSqlStatement("CREATE TABLE config_secrets (id BIGINT)");
        });
    deployment.spec.siteKey = "by-host";
    EXPECT_THROW(registerIt(), std::invalid_argument);
    deployment.spec = good;
    deployment.spec.settings = {{"a", "b"}};
    EXPECT_THROW(registerIt(), std::invalid_argument);
    deployment.spec = good;
    deployment.spec.firstDomain = ActivePrimaryDomain("https://acme.example");
    EXPECT_THROW(registerIt(), std::invalid_argument);
    deployment.spec = good;
    deployment.spec.databaseName = "acme host=elsewhere";
    EXPECT_THROW(registerIt(), std::invalid_argument);
    deployment.spec.databaseName = "Acme-Live";
    EXPECT_THROW(registerIt(), std::runtime_error) << "a usable name, but no such database";
    EXPECT_FALSE(deployment.Row().has_value());

    deployment.spec = good;
    deployment.spec.firstDomain = ActivePrimaryDomain("acme.example");
    registerIt();
    EXPECT_THROW(registerIt(), std::runtime_error) << "the key is taken";
    deployment.spec.siteKey = "birch";
    EXPECT_THROW(registerIt(), std::runtime_error) << "the database is taken";
    // Another site can't take its domain either, whichever way it's added.
    deployment.spec.databaseName += "_2";
    try {
        registerIt();
        ADD_FAILURE() << "the domain is taken";
    } catch (const std::runtime_error& e) {
        EXPECT_NE(std::string(e.what()).find("acme.example"), std::string::npos) << e.what();
    }
    EXPECT_THROW(deployment.Provision(), std::runtime_error);
    EXPECT_FALSE(deployment.Row("birch").has_value());
}

// --- SetPrimaryDomain

TEST(ProvisioningTest, SettingThePrimaryDomainMovesTheSitesOwnAddressToo) {
    Deployment deployment;
    deployment.spec.firstDomain = ActivePrimaryDomain("acme.platform.example");
    deployment.Provision();
    const auto add = [&](const std::string& domain, std::string_view status) {
        deployment.InControl([&](Transaction& transaction, auto& tenants, auto& domains) {
            TableHelpers::TenantDomainRow row;
            row.tenantId = tenants.LookupBySiteKey(transaction, "acme")->id;
            row.domain = domain;
            row.status = std::string(status);
            domains.Insert(transaction, row);
        });
    };
    add("www.acme.example", DbSchema::kDomainStatusActive);
    add("waiting.example", DbSchema::kDomainStatusPendingDns);
    const auto setPrimary = [&](std::string_view site, std::string_view domain) {
        SetPrimaryDomain(deployment.control, *deployment.controlHelper, site, domain,
            deployment.secretsAtRest);
    };
    EXPECT_THROW(setPrimary("nobody", "www.acme.example"), std::runtime_error);
    EXPECT_THROW(setPrimary("acme", "nobody.example"), std::runtime_error);
    EXPECT_THROW(setPrimary("acme", "waiting.example"), std::runtime_error);
    deployment.InControl([&](Transaction& transaction, auto& tenants, auto& domains) {
        TableHelpers::TenantDomainRow row;
        row.tenantId = tenants.Insert(transaction, MakeRow("birch", "tenant_birch"));
        row.domain = "birch.example";
        row.status = std::string(DbSchema::kDomainStatusActive);
        domains.Insert(transaction, row);
    });
    EXPECT_THROW(setPrimary("acme", "birch.example"), std::runtime_error) << "another site's";
    deployment.SetStatus(DbSchema::kTenantStatusProvisioning);
    EXPECT_THROW(setPrimary("acme", "www.acme.example"), std::runtime_error) << "not set up yet";
    deployment.SetStatus(DbSchema::kTenantStatusActive);
    EXPECT_THROW(SetPrimaryDomain(deployment.control, *deployment.controlHelper, "acme",
        "www.acme.example", nullptr), std::invalid_argument);
    EXPECT_EQ(deployment.Setting("website_address"), "acme.platform.example");

    setPrimary("acme", "www.acme.example");
    EXPECT_EQ(deployment.Setting("website_address"), "www.acme.example");
    EXPECT_EQ(deployment.Setting("website_address_login"), "https://www.acme.example/");
    for (const auto& row : deployment.Domains()) {
        EXPECT_EQ(row.isPrimary, row.domain == "www.acme.example") << row.domain;
    }

    // As if the last one had stopped between the two databases.
    deployment.InControl([&](Transaction& transaction, auto&, auto& domains) {
        domains.SetPrimary(transaction,
            domains.LookupByDomain(transaction, "acme.platform.example")->id);
    });
    setPrimary("acme", "www.acme.example");
    deployment.InControl([&](Transaction& transaction, auto&, auto& domains) {
        EXPECT_TRUE(domains.LookupByDomain(transaction, "www.acme.example")->isPrimary);
    });
}

// --- MigrateAllTenants: iterates active tenants in id order via the injected fn.

// The migration step reaches the site's own database, not the override's.
TEST(ProvisioningTest, MigratesTheDatabaseTheSitesRowNames) {
    Deployment deployment;
    deployment.siteScratch.Create();
    MakeNamedDatabaseHelper(deployment.siteScratch.Name()).RunInTransaction("tables",
        [](Transaction& transaction) {
            StoredProcedures::CreateNowUs(transaction);
            DbOps::CreateTable(transaction,
                GlobalDatabaseTestSupport::GetInstance().GetDatabaseInfo(),
                DbSchema::kSchemaMigrationsTable);
        });
    std::string migrated;
    const std::vector<Migration::Migration> migrations = {
        {"app/0001_look", [&](Transaction& transaction) {
             migrated =
                 transaction.RunSqlStatementReturningOneValue("SELECT current_database()");
         }}};
    MakeProductionTenantMigrateFn(migrations)(MakeRow("acme", deployment.siteScratch.Name()));
    EXPECT_EQ(migrated, deployment.siteScratch.Name());
}

TEST(ProvisioningTest, MigrateAllTenantsVisitsActiveTenantsInOrder) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction(
        "MigrateAllTenantsVisitsActive", [&](Transaction& transaction) {
            TransactionProviderPtr provider =
                MakeTestTransactionProvider(transaction);
            DatabaseHelper db = testDb.GetDatabaseHelper();

            TableHelpers::Tenants tenants(db);
            tenants.Insert(transaction, MakeRow("alpha", "tenant_alpha"));
            tenants.Insert(transaction, MakeRow("beta", "tenant_beta"));
            // A suspended tenant must be skipped, and an unfinished one.
            tenants.Insert(transaction, MakeRow(
                "gamma", "tenant_gamma",
                std::string(DbSchema::kTenantStatusSuspended)));
            tenants.Insert(transaction, MakeRow(
                "delta", "tenant_delta",
                std::string(DbSchema::kTenantStatusProvisioning)));

            std::vector<std::string> visited;
            TenantMigrateFn migrateTenant =
                [&](const TableHelpers::TenantRow& tenant) {
                    visited.push_back(tenant.siteKey);
                    return Migration::MigrationResult{};
                };

            MigrateAllTenantsResult result =
                MigrateAllTenants(provider, db, migrateTenant);

            const std::vector<std::string> expected{"alpha", "beta"};
            EXPECT_EQ(visited, expected);                    // active only, id order
            EXPECT_EQ(result.migratedSiteKeys, expected);
        });
}

TEST(ProvisioningTest, MigrateAllTenantsAbortsOnFirstFailure) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction(
        "MigrateAllTenantsAborts", [&](Transaction& transaction) {
            TransactionProviderPtr provider =
                MakeTestTransactionProvider(transaction);
            DatabaseHelper db = testDb.GetDatabaseHelper();

            TableHelpers::Tenants tenants(db);
            tenants.Insert(transaction, MakeRow("first", "tenant_first"));
            tenants.Insert(transaction, MakeRow("second", "tenant_second"));

            std::vector<std::string> visited;
            TenantMigrateFn migrateTenant =
                [&](const TableHelpers::TenantRow& tenant)
                -> Migration::MigrationResult {
                    visited.push_back(tenant.siteKey);
                    if (tenant.siteKey == "first") {
                        throw Migration::MigrationFailure("app/0001", "boom");
                    }
                    return Migration::MigrationResult{};
                };

            EXPECT_THROW(MigrateAllTenants(provider, db, migrateTenant),
                         Migration::MigrationFailure);
            // Aborted after the first tenant — the second was never touched.
            const std::vector<std::string> expected{"first"};
            EXPECT_EQ(visited, expected);
        });
}

}  // namespace
}  // namespace Tenancy
