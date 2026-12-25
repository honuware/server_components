#include "control_database.h"

#include <cstdlib>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "db_schema/make_control_database_info.h"
#include "db_schema/schema_migrations.h"
#include "db_schema/tenants.h"
#include "sql_util/database_access/db_and_table_operations.h"
#include "sql_util/stored_procedures/now_us.h"
#include "test/src/util/scoped_environment.h"
#include "test/src/util/scratch_database.h"

namespace Tenancy {
namespace {

// The two env vars ControlDatabaseName reads. Scrubbed on entry/exit so a value
// from one test (or an ambient value) cannot influence another.
constexpr const char* kControlDbEnvVars[] = {
    "HONUWARE_CONTROL_DB_NAME",
    "KNOTTYYOGA_CONTROL_DB_NAME",
};

void SetEnv(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, /*overwrite=*/1);
#endif
}

void UnsetEnv(const char* name) {
#ifdef _WIN32
    _putenv_s(name, "");
#else
    unsetenv(name);
#endif
}

std::optional<std::string> GetEnv(const char* name) {
    const char* value = std::getenv(name);
    if (value == nullptr) return std::nullopt;
    return std::string(value);
}

// Snapshots + clears the control env vars on entry, restores on exit.
class EnvScope {
public:
    EnvScope() {
        for (const char* name : kControlDbEnvVars) {
            saved_.emplace_back(name, GetEnv(name));
            UnsetEnv(name);
        }
    }
    ~EnvScope() {
        for (const auto& entry : saved_) {
            if (entry.second) SetEnv(entry.first, entry.second->c_str());
            else UnsetEnv(entry.first);
        }
    }
private:
    std::vector<std::pair<const char*, std::optional<std::string>>> saved_;
};

TEST(ControlDatabaseTest, DefaultsToHonuwareControl) {
    EnvScope scope;
    EXPECT_EQ(ControlDatabaseName(), "honuware_control");
}

TEST(ControlDatabaseTest, HonuwareEnvOverride) {
    EnvScope scope;
    SetEnv("HONUWARE_CONTROL_DB_NAME", "my_control");
    EXPECT_EQ(ControlDatabaseName(), "my_control");
}

TEST(ControlDatabaseTest, LegacyEnvFallback) {
    EnvScope scope;
    SetEnv("KNOTTYYOGA_CONTROL_DB_NAME", "legacy_control");
    EXPECT_EQ(ControlDatabaseName(), "legacy_control");
}

TEST(ControlDatabaseTest, CanonicalWinsOverLegacy) {
    EnvScope scope;
    SetEnv("HONUWARE_CONTROL_DB_NAME", "canonical_control");
    SetEnv("KNOTTYYOGA_CONTROL_DB_NAME", "legacy_control");
    EXPECT_EQ(ControlDatabaseName(), "canonical_control");
}

TEST(ControlDatabaseTest, EmptyEnvUsesDefault) {
    // No legacy var set, so the empty-vs-absent platform difference does not
    // matter (see the Windows _putenv_s gotcha): both yield the default.
    EnvScope scope;
    SetEnv("HONUWARE_CONTROL_DB_NAME", "");
    EXPECT_EQ(ControlDatabaseName(), "honuware_control");
}

std::string OneValue(DatabaseHelper database, std::string_view sql) {
    std::string value;
    database.RunInTransaction("ControlDatabaseTest", [&](Transaction& transaction) {
        value = transaction.RunSqlStatementReturningOneValue(sql);
    });
    return value;
}

// A control database as it was before tenant_domains: what CREATE TABLE IF NOT
// EXISTS alone could not bring up to date.
TEST(ControlDatabaseTest, OneMadeBeforeTheDomainsTableGainsItAndKeepsItsRows) {
    const ScratchDatabase scratch("ctl_old");
    ScopedEnvironment environment({
        {"HONUWARE_CONTROL_DB_NAME", scratch.Name()}, {"HONUWARE_DB_NAME", "postgres"}});
    scratch.Create();
    MakeNamedDatabaseHelper(scratch.Name()).RunInTransaction("old", [&](Transaction& transaction) {
        StoredProcedures::CreateNowUs(transaction);
        const auto info = DbSchema::MakeControlDatabaseInfo(scratch.Name());
        DbOps::CreateTable(transaction, info, DbSchema::kTenantsTable);
        DbOps::CreateTable(transaction, info, DbSchema::kSchemaMigrationsTable);
        transaction.RunSqlStatement("ALTER TABLE tenants DROP COLUMN status_before_setup");
        transaction.RunSqlStatement("INSERT INTO tenants (site_key, database_name, display_name) "
            "VALUES ('kept', 'kept_db', 'Kept Studio')");
    });

    EnsureControlDatabase();
    EnsureControlDatabase();  // running it again changes nothing

    DatabaseHelper control = MakeControlDatabaseHelper();
    EXPECT_EQ(OneValue(control, "SELECT current_database()"), scratch.Name())
        << "HONUWARE_DB_NAME must not move the control database";
    EXPECT_EQ(OneValue(control, "SELECT display_name FROM tenants"), "Kept Studio");
    EXPECT_EQ(OneValue(control, "SELECT status_before_setup FROM tenants"), "");
    EXPECT_EQ(OneValue(control, "SELECT COUNT(*) FROM tenant_domains"), "0");
    EXPECT_EQ(OneValue(control, "SELECT COUNT(*) FROM schema_migrations "
        "WHERE id = 'control/0001_tenant_domains'"), "1");
    EXPECT_EQ(OneValue(control, "SELECT COUNT(*) FROM pg_indexes "
        "WHERE indexname = 'tenant_domains_one_primary_idx'"), "1");
    // Phase 12's tables came too, and what support did is only ever added to.
    EXPECT_EQ(OneValue(control, "SELECT COUNT(*) FROM operator_codes"), "0");
    EXPECT_EQ(OneValue(control, "SELECT COUNT(*) FROM site_daily_totals"), "0");
    EXPECT_EQ(OneValue(control, "SELECT COUNT(*) FROM pg_trigger "
        "WHERE tgrelid = 'support_events'::regclass AND NOT tgisinternal"), "2");
}

TEST(ControlDatabaseTest, ANewOneHasEveryTable) {
    const ScratchDatabase scratch("ctl_new");
    ScopedEnvironment environment({{"HONUWARE_CONTROL_DB_NAME", scratch.Name()}});
    EnsureControlDatabase();
    DatabaseHelper control = MakeControlDatabaseHelper();
    EXPECT_EQ(OneValue(control, "SELECT COUNT(*) FROM tenants"), "0");
    EXPECT_EQ(OneValue(control, "SELECT COUNT(*) FROM tenant_domains"), "0");
    EXPECT_EQ(OneValue(control, "SELECT COUNT(*) FROM site_jobs"), "0");
    EXPECT_EQ(OneValue(control, "SELECT COUNT(*) FROM site_job_events"), "0");
    EXPECT_EQ(OneValue(control, "SELECT COUNT(*) FROM schema_migrations"), "6");
    for (const char* table : {"operator_codes", "operator_sessions", "support_sign_ins",
             "support_events", "site_daily_totals"}) {
        EXPECT_EQ(OneValue(control, std::string("SELECT COUNT(*) FROM ") + table), "0") << table;
    }
}

}  // namespace
}  // namespace Tenancy
