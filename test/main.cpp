#include <iostream>
#include <string>

#include <gtest/gtest.h>

#include "db_schema/make_framework_tables.h"
#include "db_schema/make_live_tables.h"
#include "db_schema/make_video_tables.h"
#include "db_schema/tenants.h"
#include "endpoints/register_framework_endpoints.h"
#include "endpoints/register_live_endpoints.h"
#include "endpoints/register_video_endpoints.h"
#include "sql_util/schema/database_info.h"
#include "test/src/util/global_database_test_support.h"

// Standalone honuware component test runner.
//
// The shared harness (honuware_testing) is application-agnostic: it takes the
// composed schema as an INJECTED input rather than calling any app composition
// root. This repo has no application, so we compose a FRAMEWORK-ONLY schema
// (MakeFrameworkTables — auth/identity, admin metadata, framework infra, photos)
// and hand it to the harness, exactly as an app test main would inject its own
// MakeDatabaseInfo. A dedicated database name keeps this isolated from any app's
// test database on the same Postgres instance.
int main(int argc, char** argv)
{
    // Anchor the framework endpoint translation units into the link so their
    // self-registering routes exist (otherwise every framework route 404s). This
    // is the framework analogue of the app's Endpoints::RegisterAllEndpoints().
    Endpoints::RegisterFrameworkEndpoints();
    // The opt-in video routes, as an app that uses video adds them.
    Endpoints::RegisterVideoEndpoints();
    // The opt-in live routes, likewise.
    Endpoints::RegisterLiveEndpoints();

    // Phase 10.2: compose the base name with the compile-time platform token, so
    // a Linux gate and a Windows run of this repo drive different physical
    // databases ("honuware_test_linux" / "honuware_test_windows") and can run
    // concurrently against one shared PostgreSQL.
    const std::string testDatabaseName = ComposeTestDatabaseName(kTestDatabaseName);
    DbSchema::DatabaseInfo databaseInfo(testDatabaseName);
    DbSchema::MakeFrameworkTables(databaseInfo);
    // Compose the control-plane `tenants` table into the primary test schema so
    // the tenancy table-helper / resolver tests run against the ordinary harness.
    // (schema_migrations is already part of the framework set, so only tenants is
    // added here — not the full MakeControlDatabaseInfo, which would duplicate it.)
    DbSchema::MakeTenantsTable(databaseInfo);
    // The opt-in video component, composed as an app that uses video does.
    DbSchema::MakeVideoTables(databaseInfo);
    DbSchema::MakeLiveTables(databaseInfo);

    if(!GlobalDatabaseTestSupport::Initialize(databaseInfo)) {
        std::cout << "Failed to initialize GlobalDatabaseTestSupport." << std::endl;
        return -1;
    }
    testing::InitGoogleTest(&argc, argv);
    int ret = RUN_ALL_TESTS();
    GlobalDatabaseTestSupport::Shutdown();
    return ret;
}
