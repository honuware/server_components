#include "business_logic/create_video_tables.h"

#include <map>
#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/create_framework_tables.h"
#include "db_schema/make_framework_tables.h"
#include "db_schema/permissions.h"
#include "db_schema/video_access_permissions.h"
#include "db_schema/video_share_links.h"
#include "db_schema/video_sources.h"
#include "db_schema/videos.h"
#include "sql_util/table_helpers/admin_column_data_info.h"
#include "sql_util/table_helpers/admin_column_redactions.h"
#include "sql_util/table_helpers/admin_nested_tables.h"
#include "sql_util/table_helpers/admin_top_level_tables.h"
#include "sql_util/table_helpers/permissions.h"
#include "sql_util/table_helpers/photo_support_tables.h"
#include "test/src/util/database_test_helper.h"

namespace {

using ::testing::Contains;
using ::testing::Not;

// Every table the two functions write to.
const std::vector<std::string> kWrittenTables = {
    "permissions", "photo_support_tables", "admin_top_level_tables", "admin_nested_tables",
    "admin_column_data_info", "admin_column_friendly_names", "admin_table_friendly_names",
    "admin_table_display_template", "admin_column_redactions", "chapter_kinds",
};

std::map<std::string, std::string> RowCounts(Transaction& transaction) {
    std::map<std::string, std::string> counts;
    for (const std::string& table : kWrittenTables) {
        counts[table] = transaction.RunSqlStatementReturningOneValue("SELECT count(*) FROM " + table);
    }
    return counts;
}

void SeedFramework(Transaction& transaction, TestDatabaseUtil& testDb) {
    DbSchema::DatabaseInfo info("video_seed_test");
    PopulateFrameworkTables(transaction, testDb.GetDatabaseHelper(), info);
}

TEST(VideoSeedDataTest, SeedAddsThePermissionAndPosterSupport) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoSeed", [&](Transaction& transaction) {
        SeedFramework(transaction, testDb);
        PopulateVideoSeedData(transaction);

        TableHelpers::Permissions permissions(testDb.GetDatabaseHelper());
        const KeyValueTable row =
            permissions.GetPermission(transaction, DbSchema::kPermissionManageVideos);
        EXPECT_EQ(row.at(std::string(DbSchema::kPermissionsDescription)),
                  DbSchema::kPermissionManageVideosDescription);
        // Not something a studio sells.
        EXPECT_EQ(row.at(std::string(DbSchema::kPermissionsIsPricingEligible)), "f");

        TableHelpers::PhotoSupportTables photos(testDb.GetDatabaseHelper());
        EXPECT_TRUE(photos.IsPhotoSupportedForTable(transaction, DbSchema::kVideosTable));
    });
}

TEST(VideoSeedDataTest, SeedAndMetadataTwiceAddNothingTheSecondTime) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoSeedTwice", [&](Transaction& transaction) {
        SeedFramework(transaction, testDb);
        const auto before = RowCounts(transaction);
        PopulateVideoSeedData(transaction);
        PopulateVideoAdminMetadata(transaction);
        const auto once = RowCounts(transaction);
        for (const std::string& table : kWrittenTables) {
            EXPECT_GT(std::stoll(once.at(table)), std::stoll(before.at(table))) << table;
        }

        PopulateVideoSeedData(transaction);
        PopulateVideoAdminMetadata(transaction);
        EXPECT_EQ(RowCounts(transaction), once);
    });
}

// A studio may have reworded a row since; running again keeps its words.
TEST(VideoSeedDataTest, ASecondRunKeepsWhatWasChanged) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoSeedKeeps", [&](Transaction& transaction) {
        PopulateVideoSeedData(transaction);
        PopulateVideoAdminMetadata(transaction);
        TableHelpers::Permissions permissions(testDb.GetDatabaseHelper());
        const int64_t id = std::stoll(permissions
            .GetPermission(transaction, DbSchema::kPermissionManageVideos)
            .at(std::string(DbSchema::kPermissionsId)));
        permissions.SetDescription(transaction, id, "Runs the video page");

        PopulateVideoSeedData(transaction);

        EXPECT_EQ(permissions.GetPermission(transaction, DbSchema::kPermissionManageVideos)
                      .at(std::string(DbSchema::kPermissionsDescription)),
                  "Runs the video page");
    });
}

TEST(VideoSeedDataTest, MetadataIsReadableThroughTheAdminHelpers) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoMetadata", [&](Transaction& transaction) {
        PopulateVideoAdminMetadata(transaction);
        DatabaseHelper db = testDb.GetDatabaseHelper();

        const StringArray topLevel =
            TableHelpers::AdminTopLevelTables(db).GetAdminTopLevelTables(transaction);
        const StringArray nested =
            TableHelpers::AdminNestedTables(db).GetAdminNestedTables(transaction);
        EXPECT_THAT(topLevel, Contains("videos"));
        EXPECT_THAT(topLevel, Contains("video_sources"));
        EXPECT_THAT(topLevel, Contains("video_access_permissions"));
        EXPECT_THAT(nested, Contains("video_sources"));
        EXPECT_THAT(nested, Contains("video_access_permissions"));

        // Every column with details is a real column of its table, and its table
        // is top-level (without that, the editor never reads the details).
        const StringArray missing = StringArrayFromKeyValueTableArrayColumn(
            transaction.RunSqlStatementReturningKeyValueTableArray(
                "SELECT i.table_name || '.' || i.column_name AS name "
                "FROM admin_column_data_info i WHERE i.table_name LIKE 'video%' "
                "AND (NOT EXISTS (SELECT 1 FROM information_schema.columns c "
                "  WHERE c.table_name = i.table_name AND c.column_name = i.column_name) "
                "OR NOT EXISTS (SELECT 1 FROM admin_top_level_tables t "
                "  WHERE t.name = i.table_name))"));
        EXPECT_THAT(missing, ::testing::IsEmpty());

        TableHelpers::AdminColumnDataInfo dataInfo(db);
        KeyValueTable title;
        ASSERT_TRUE(dataInfo.GetAdminColumnDataInfo(
            transaction, DbSchema::kVideosTable, DbSchema::kVideosTitle, title));
        EXPECT_EQ(title.at("label"), "Title");
        EXPECT_EQ(title.at("required"), "t");
    });
}

// A share link's hash is a credential: the table is in no list the generic CRUD
// endpoints read from, and the hash is redacted besides.
TEST(VideoSeedDataTest, ShareLinksAreKeptOutOfTheAdminTables) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoShareLinksHidden", [&](Transaction& transaction) {
        PopulateVideoSeedData(transaction);
        PopulateVideoAdminMetadata(transaction);

        const std::string table(DbSchema::kVideoShareLinksTable);
        for (const char* list : { "admin_top_level_tables", "admin_nested_tables", "allowed_tables" }) {
            EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                std::string("SELECT count(*) FROM ") + list + " WHERE name = $1", table), "0") << list;
        }
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT count(*) FROM admin_column_redactions WHERE table_name = $1 AND column_name = $2",
            table, std::string(DbSchema::kVideoShareLinksTokenHash)), "1");
    });
}

// The words of a video only some may watch, and what people searched for: neither
// may be read through the generic CRUD endpoints, which don't ask who may watch.
TEST(VideoSeedDataTest, TranscriptsAndSearchTotalsAreKeptOutOfTheAdminTables) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoTranscriptsHidden", [&](Transaction& transaction) {
        PopulateVideoSeedData(transaction);
        PopulateVideoAdminMetadata(transaction);
        for (const char* list : { "admin_top_level_tables", "admin_nested_tables", "allowed_tables" }) {
            EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                std::string("SELECT count(*) FROM ") + list + " WHERE name IN "
                "('video_transcript_lines', 'video_search_totals')"), "0") << list;
        }
    });
}

// An app that uses honuware without video gets none of these rows.
TEST(VideoSeedDataTest, TheFrameworksSeedHasNoVideo) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoNotInFramework", [&](Transaction& transaction) {
        SeedFramework(transaction, testDb);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT count(*) FROM permissions WHERE name LIKE '%video%'"), "0");
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT count(*) FROM admin_top_level_tables WHERE name LIKE '%video%'"), "0");
    });
}

}  // namespace
