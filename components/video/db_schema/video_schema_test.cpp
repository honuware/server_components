#include <algorithm>
#include <set>
#include <string>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/create_video_tables.h"
#include "db_schema/make_framework_tables.h"
#include "db_schema/make_video_tables.h"
#include "db_schema/video_access_permissions.h"
#include "db_schema/video_share_links.h"
#include "db_schema/video_sources.h"
#include "db_schema/video_transcripts.h"
#include "db_schema/videos.h"
#include "sql_util/database_access/database_metadata.h"
#include "sql_util/database_access/schema_check.h"
#include "test/src/util/database_test_helper.h"

namespace DbSchema {
namespace {

using ::testing::ElementsAre;
using ::testing::UnorderedElementsAre;

DatabaseInfo ComposedInfo() {
    DatabaseInfo info("video_schema_test");
    MakeFrameworkTables(info);
    MakeVideoTables(info);
    return info;
}

// True when the database refuses the statement. In a savepoint, so the test's
// transaction can go on.
bool IsRefused(Transaction& transaction, const std::string& sql) {
    transaction.RunSqlStatement("SAVEPOINT video_schema_refusal");
    bool refused = false;
    try {
        transaction.RunSqlStatement(sql);
    } catch (const std::exception&) {
        refused = true;
    }
    transaction.RunSqlStatement("ROLLBACK TO SAVEPOINT video_schema_refusal");
    return refused;
}

std::string AddVideo(Transaction& transaction, TestDatabaseUtil& testDb) {
    const int64_t owner = testDb.AddPerson(transaction, "schema-owner@example.com", "O", "W", "hash");
    return transaction.RunSqlStatementReturningOneValue(
        "INSERT INTO videos (title, owner_person_id) VALUES ('One', $1::bigint) RETURNING id",
        std::to_string(owner));
}

// The startup check an app's server runs (schema_check.h), against tables built
// by CreateVideoTables rather than by the test harness.
TEST(VideoSchemaTest, CreateVideoTablesBuildsEveryTableAndColumn) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoSchemaCreate", [&](Transaction& transaction) {
        CreateVideoTables(transaction, ComposedInfo());

        const DbMeta::MissingSchema missing =
            DbMeta::FindMissingSchema(transaction, ComposedInfo());
        EXPECT_TRUE(missing.Empty()) << DbMeta::DescribeMissingSchema(missing);
    });
}

TEST(VideoSchemaTest, CreationOrderMatchesMakeVideoTables) {
    DatabaseInfo framework("framework_only");
    MakeFrameworkTables(framework);
    const DatabaseInfo composed = ComposedInfo();

    std::set<std::string> added;
    for (const std::string& table : composed.GetAllTables()) {
        added.insert(table);
    }
    for (const std::string& table : framework.GetAllTables()) {
        added.erase(table);
    }
    std::set<std::string> created;
    for (std::string_view table : VideoTableCreationOrder()) {
        created.insert(std::string(table));
    }

    EXPECT_EQ(added, created);
    EXPECT_EQ(added, (std::set<std::string>{
        "videos", "video_sources", "video_access_permissions", "video_share_links",
        "video_templates", "chapter_kinds", "video_chapters", "video_categories",
        "video_instructors", "video_tags", "video_tag_assignments", "video_watches",
        "video_saves", "video_saved_views", "video_transcript_lines", "video_search_totals" }));
}

// An app that calls none of the video functions gets no video table.
TEST(VideoSchemaTest, TheFrameworksOwnTablesHaveNoVideo) {
    DatabaseInfo framework("framework_only");
    MakeFrameworkTables(framework);
    for (const std::string& table : framework.GetAllTables()) {
        EXPECT_EQ(table.find("video"), std::string::npos) << table;
    }
}

TEST(VideoSchemaTest, EveryChildTableReferencesVideos) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoSchemaChildren", [&](Transaction& transaction) {
        EXPECT_THAT(DbMeta::ListChildTables(transaction, kVideosTable), UnorderedElementsAre(
            "video_sources", "video_access_permissions", "video_share_links", "video_chapters",
            "video_instructors", "video_tag_assignments", "video_watches", "video_saves",
            "video_transcript_lines"));
    });
}

TEST(VideoSchemaTest, AVideoStartsWithNoCategoryAndNoAddedTime) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoSchemaLibraryDefaults", [&](Transaction& transaction) {
        const std::string video = AddVideo(transaction, testDb);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT count(*) FROM videos WHERE id = $1::bigint AND category_id IS NULL "
            "AND added_at IS NULL", video), "1");
    });
}

// Postgres uses an index on an expression only for a query with the very same one.
TEST(VideoSchemaTest, SearchingTranscriptsUsesItsIndex) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoSchemaTranscriptIndex", [&](Transaction& transaction) {
        CreateVideoTranscriptIndexes(transaction);
        CreateVideoTranscriptIndexes(transaction);
        transaction.RunSqlStatement("SET LOCAL enable_seqscan = off");
        std::string plan;
        for (const KeyValueTable& row : transaction.RunSqlStatementReturningKeyValueTableArray(
                 "EXPLAIN SELECT l.id FROM video_transcript_lines l WHERE "
                 + SearchableWords("l.words") + " @@ to_tsquery('simple', $1)", "hollow")) {
            plan += row.begin()->second + "\n";
        }
        EXPECT_NE(plan.find("video_transcript_lines_words_index"), std::string::npos) << plan;
    });
}

TEST(VideoSchemaTest, ATranscriptLineEndsNoSoonerThanItStarts) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoSchemaTranscriptTimes", [&](Transaction& transaction) {
        const std::string insert = "INSERT INTO video_transcript_lines "
            "(video_id, language, words, start_ms, end_ms) VALUES ("
            + AddVideo(transaction, testDb) + ", 'en', 'Hello', ";
        EXPECT_FALSE(IsRefused(transaction, insert + "5, 5)"));
        EXPECT_TRUE(IsRefused(transaction, insert + "5, 4)"));
        EXPECT_TRUE(IsRefused(transaction, insert + "-1, 4)"));
    });
}

TEST(VideoSchemaTest, OneRowForEachPairInTheLibraryTables) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoSchemaLibraryPairs", [&](Transaction& transaction) {
        const std::string video = AddVideo(transaction, testDb);
        const std::string person = transaction.RunSqlStatementReturningOneValue(
            "SELECT owner_person_id FROM videos WHERE id = $1::bigint", video);
        transaction.RunSqlStatement("INSERT INTO video_tags (name) VALUES ('Rope')");
        transaction.RunSqlStatement("INSERT INTO video_categories (name) VALUES ('Rope')");
        const std::string pair = "(" + video + ", " + person + ")";
        const std::vector<std::string> inserts = {
            "INSERT INTO video_instructors (video_id, person_id) VALUES " + pair,
            "INSERT INTO video_watches (video_id, person_id) VALUES " + pair,
            "INSERT INTO video_saves (video_id, person_id) VALUES " + pair,
            "INSERT INTO video_tag_assignments (video_id, tag_id) SELECT " + video
                + ", id FROM video_tags",
            "INSERT INTO video_saved_views (person_id, name, stack) VALUES (" + person
                + ", 'Mine', '{}')",
        };
        for (const std::string& insert : inserts) {
            transaction.RunSqlStatement(insert);
            EXPECT_TRUE(IsRefused(transaction, insert)) << insert;
        }
        // Names are one whatever their capitals, and have no outer spaces.
        EXPECT_TRUE(IsRefused(transaction, "INSERT INTO video_tags (name) VALUES ('ROPE')"));
        EXPECT_TRUE(IsRefused(transaction, "INSERT INTO video_tags (name) VALUES (' Rope ')"));
        EXPECT_TRUE(IsRefused(transaction, "INSERT INTO video_tags (name) VALUES ('')"));
        EXPECT_TRUE(IsRefused(transaction, "INSERT INTO video_categories (name) VALUES ('rope')"));
        EXPECT_TRUE(IsRefused(transaction,
            "INSERT INTO video_watches (video_id, person_id, position_ms) VALUES (" + video
                + ", " + person + ", -1)"));
    });
}

TEST(VideoSchemaTest, OnePrimarySourcePerVideoIsEnforcedByTheDatabase) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoSchemaPrimary", [&](Transaction& transaction) {
        CreateVideoTables(transaction, ComposedInfo());
        const auto indexes = DbMeta::ListUniqueIndexes(transaction, kVideoSourcesTable);
        const auto primary = std::find_if(indexes.begin(), indexes.end(),
            [](const DbMeta::UniqueIndexInfo& index) { return !index.predicate.empty(); });
        ASSERT_NE(primary, indexes.end());
        EXPECT_THAT(primary->columns, ElementsAre("video_id"));
        EXPECT_EQ(primary->predicate, "is_primary");

        const std::string video = AddVideo(transaction, testDb);
        const std::string insert =
            "INSERT INTO video_sources (video_id, provider, external_ref, is_primary) VALUES ("
            + video + ", 'youtube', ";
        transaction.RunSqlStatement(insert + "'first-one', true)");
        EXPECT_TRUE(IsRefused(transaction, insert + "'second-one', true)"));
        // Any number that aren't primary.
        EXPECT_FALSE(IsRefused(transaction, insert + "'second-one', false), ("
            + video + ", 'youtube', 'third-one', false)"));
    });
}

TEST(VideoSchemaTest, APermissionIsListedOncePerVideo) {
    // Kept, because the constraints are read out of it by reference.
    const DatabaseInfo info = ComposedInfo();
    const auto& uniques = info.GetTableInfo(kVideoAccessPermissionsTable).GetTableUniqueValues();
    ASSERT_EQ(uniques.size(), 1u);
    EXPECT_THAT(uniques[0].columns, ElementsAre("video_id", "permission_id"));

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoSchemaPermissionPair", [&](Transaction& transaction) {
        const std::string video = AddVideo(transaction, testDb);
        const std::string permission = transaction.RunSqlStatementReturningOneValue(
            "INSERT INTO permissions (name, description) VALUES ('schema_gold', 'Gold') RETURNING id");
        const std::string insert =
            "INSERT INTO video_access_permissions (video_id, permission_id) VALUES ("
            + video + ", " + permission + ")";
        transaction.RunSqlStatement(insert);
        EXPECT_TRUE(IsRefused(transaction, insert));
    });
}

TEST(VideoSchemaTest, AVideoStartsAsAPrivateDraft) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoSchemaDefaults", [&](Transaction& transaction) {
        const std::string video = AddVideo(transaction, testDb);
        const KeyValueTable row = transaction.RunSqlStatementReturningOneRow(
            "SELECT * FROM videos WHERE id = $1", video);
        EXPECT_EQ(row.at("status"), kVideoStatusDraft);
        EXPECT_EQ(row.at("visibility"), kVideoVisibilityPrivate);
        EXPECT_EQ(row.at("description"), "");
        EXPECT_EQ(row.at("duration_ms"), "");
        EXPECT_GT(std::stoll(row.at("created_at")), 0);
    });
}

TEST(VideoSchemaTest, UnknownWordsAndNegativeLengthsAreRefused) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoSchemaChecks", [&](Transaction& transaction) {
        const std::string video = AddVideo(transaction, testDb);
        const std::string where = " WHERE id = " + video;
        for (std::string_view status : { kVideoStatusDraft, kVideoStatusReady, kVideoStatusArchived }) {
            EXPECT_FALSE(IsRefused(transaction,
                "UPDATE videos SET status = '" + std::string(status) + "'" + where)) << status;
        }
        for (std::string_view visibility : { kVideoVisibilityPrivate, kVideoVisibilityLink,
                 kVideoVisibilitySignedIn, kVideoVisibilityPermission, kVideoVisibilityPublic }) {
            EXPECT_FALSE(IsRefused(transaction,
                "UPDATE videos SET visibility = '" + std::string(visibility) + "'" + where)) << visibility;
        }
        EXPECT_TRUE(IsRefused(transaction, "UPDATE videos SET status = 'live'" + where));
        EXPECT_TRUE(IsRefused(transaction, "UPDATE videos SET visibility = 'everyone'" + where));
        EXPECT_TRUE(IsRefused(transaction, "UPDATE videos SET duration_ms = -1" + where));
        EXPECT_TRUE(IsRefused(transaction,
            "INSERT INTO video_sources (video_id, provider, external_ref) VALUES ("
            + video + ", 'vimeo', '123')"));
    });
}

TEST(VideoSchemaTest, OneDefaultTemplatePerKindIsEnforcedByTheDatabase) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoSchemaTemplateDefault", [&](Transaction& transaction) {
        CreateVideoTables(transaction, ComposedInfo());
        const std::string insert =
            "INSERT INTO video_templates (name, kind, design, is_default) VALUES ";
        transaction.RunSqlStatement(insert + "('A', 'intro', '{}', true)");
        EXPECT_TRUE(IsRefused(transaction, insert + "('B', 'intro', '{}', true)"));
        EXPECT_FALSE(IsRefused(transaction, insert + "('B', 'intro', '{}', false), ('C', 'outro', '{}', true)"));
        EXPECT_TRUE(IsRefused(transaction, insert + "('D', 'poster', '{}', false)"));
    });
}

TEST(VideoSchemaTest, ChaptersOfAVideoStartAtDifferentTimes) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoSchemaChapters", [&](Transaction& transaction) {
        const std::string video = AddVideo(transaction, testDb);
        const std::string insert =
            "INSERT INTO video_chapters (video_id, title, start_ms) VALUES (" + video + ", 'A', ";
        transaction.RunSqlStatement(insert + "0)");
        EXPECT_TRUE(IsRefused(transaction, insert + "0)"));
        EXPECT_TRUE(IsRefused(transaction, insert + "-1)"));
        EXPECT_FALSE(IsRefused(transaction, insert + "1)"));
        transaction.RunSqlStatement("INSERT INTO chapter_kinds (name) VALUES ('Demo')");
        EXPECT_TRUE(IsRefused(transaction, "INSERT INTO chapter_kinds (name) VALUES ('demo')"));
    });
}

TEST(VideoSchemaTest, AShareLinkNeedsAHashOfItsOwn) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoSchemaShareHash", [&](Transaction& transaction) {
        const std::string video = AddVideo(transaction, testDb);
        const std::string insert =
            "INSERT INTO video_share_links (video_id, created_by_person_id, token_hash) "
            "SELECT id, owner_person_id, ";
        const std::string from = " FROM videos WHERE id = " + video;
        transaction.RunSqlStatement(insert + "'one-hash'" + from);
        EXPECT_TRUE(IsRefused(transaction, insert + "'one-hash'" + from));
        EXPECT_TRUE(IsRefused(transaction, insert + "NULL" + from));
    });
}

}  // namespace
}  // namespace DbSchema
