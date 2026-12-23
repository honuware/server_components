#include "business_logic/create_live_tables.h"

#include <string>

#include <gtest/gtest.h>

#include "business_logic/create_framework_tables.h"
#include "sql_util/table_helpers/live_table_test_support.h"
#include "test/src/util/database_test_helper.h"

namespace {

using LiveTest::CountRows;

// A key's hash is a credential, a message holds network addresses, and the raw editor
// would skip every rule about consent and status.
TEST(LiveAdminMetadataTest, NoLiveTableIsListedAndTheSecretsAreRedacted) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveAdmin", [&](Transaction& transaction) {
        DbSchema::DatabaseInfo info("live_admin_test");
        PopulateFrameworkTables(transaction, testDb.GetDatabaseHelper(), info);
        const int64_t before = CountRows(transaction, "admin_column_redactions");
        PopulateLiveAdminMetadata(transaction);
        PopulateLiveAdminMetadata(transaction);
        EXPECT_EQ(CountRows(transaction, "admin_column_redactions"), before + 2);
        EXPECT_EQ(CountRows(transaction, "admin_column_redactions WHERE "
            "(table_name = 'live_guest_view_keys' AND column_name = 'key_hash') "
            "OR (table_name = 'live_signals' AND column_name = 'body')"), 2);
        for (const char* list : { "admin_top_level_tables", "admin_nested_tables", "allowed_tables" }) {
            EXPECT_EQ(CountRows(transaction, std::string(list) + " WHERE name LIKE 'live%'"), 0) << list;
        }
    });
}

}  // namespace
