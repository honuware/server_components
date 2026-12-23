#include "sql_util/table_helpers/assistant_prompt_snapshots.h"

#include <gtest/gtest.h>

#include "db_schema/assistant_tables.h"
#include "sql_util/table_helpers/assistant_conversations.h"
#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

void SetLastUsed(Transaction& transaction, std::string_view toolsHash, int64_t us) {
    transaction.RunSqlStatement(
        "UPDATE assistant_prompt_snapshots SET last_used_us = $1 WHERE tools_hash = $2",
        std::to_string(us), toolsHash);
}

TEST(AssistantPromptSnapshotsTableTest, ASnapshotComesBackByteForByte) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SnapshotsSave", [&](Transaction& transaction) {
        AssistantPromptSnapshots snapshots(testDb.GetDatabaseHelper());
        const std::string tools = "[ {\"b\":1,  \"a\":\"caf\xC3\xA9\"} ]";
        const std::string system = "[{\"text\":\"line\\nline\"}]";

        snapshots.SaveSnapshot(transaction, "t", "s", tools, system);

        const KeyValueTable row = snapshots.GetSnapshot(transaction, "t", "s");
        EXPECT_EQ(row.at(std::string(DbSchema::kAssistantPromptSnapshotsToolsJson)), tools);
        EXPECT_EQ(row.at(std::string(DbSchema::kAssistantPromptSnapshotsSystemJson)), system);
        EXPECT_TRUE(snapshots.GetSnapshot(transaction, "t", "another").empty());
    });
}

TEST(AssistantPromptSnapshotsTableTest, SavingItAgainKeepsOneAndMarksItUsed) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SnapshotsSaveAgain", [&](Transaction& transaction) {
        AssistantPromptSnapshots snapshots(testDb.GetDatabaseHelper());
        snapshots.SaveSnapshot(transaction, "t", "s", "[]", "[]");
        SetLastUsed(transaction, "t", 5);

        snapshots.SaveSnapshot(transaction, "t", "s", "[]", "[]");

        const KeyValueTable row = snapshots.GetSnapshot(transaction, "t", "s");
        EXPECT_GT(std::stoll(row.at(std::string(DbSchema::kAssistantPromptSnapshotsLastUsedUs))), 5);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                      "SELECT count(*) FROM assistant_prompt_snapshots"), "1");
    });
}

TEST(AssistantPromptSnapshotsTableTest, OnlyUnusedOnesAreDeletedAndNotTheRecentOnes) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SnapshotsDeleteUnused", [&](Transaction& transaction) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        AssistantPromptSnapshots snapshots(db);
        const int64_t person = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
        for (const char* tools : { "used", "unused", "recent" }) {
            snapshots.SaveSnapshot(transaction, tools, "s", "[]", "[]");
            SetLastUsed(transaction, tools, 5);
        }
        SetLastUsed(transaction, "recent", 10);
        AssistantConversations(db).AddConversation(
            transaction, person, DbSchema::kAssistantTierMember, "used", "s");
        // Half a match is no use of the snapshot.
        AssistantConversations(db).AddConversation(
            transaction, person, DbSchema::kAssistantTierMember, "unused", "another");

        EXPECT_EQ(snapshots.DeleteUnused(transaction, 10), 1);
        EXPECT_FALSE(snapshots.GetSnapshot(transaction, "used", "s").empty());
        EXPECT_TRUE(snapshots.GetSnapshot(transaction, "unused", "s").empty());
        EXPECT_FALSE(snapshots.GetSnapshot(transaction, "recent", "s").empty());
    });
}

}  // namespace
}  // namespace TableHelpers
