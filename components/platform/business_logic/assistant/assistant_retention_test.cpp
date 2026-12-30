#include "business_logic/assistant/assistant_retention.h"

#include <string>

#include <gtest/gtest.h>

#include "business_logic/person_merge/person_merge_helper.h"
#include "db_schema/assistant_tables.h"
#include "sql_util/table_helpers/assistant_actions.h"
#include "sql_util/table_helpers/assistant_conversation_troubles.h"
#include "sql_util/table_helpers/assistant_conversations.h"
#include "sql_util/table_helpers/assistant_messages.h"
#include "sql_util/table_helpers/assistant_notice_acknowledgements.h"
#include "sql_util/table_helpers/assistant_person_usage_daily.h"
#include "sql_util/table_helpers/assistant_prompt_snapshots.h"
#include "sql_util/table_helpers/assistant_usage_monthly.h"
#include "sql_util/table_helpers/assistant_visitor_usage_daily.h"
#include "sql_util/table_helpers/assistant_visitors.h"
#include "test/src/util/database_test_helper.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"

namespace Assistant {
namespace {

constexpr int64_t kHourUs = 3'600LL * 1'000'000LL;
constexpr int64_t kDayUs = 24LL * kHourUs;

int64_t NowUs(Transaction& transaction) {
    return std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT now_us()"));
}

int64_t CountRows(Transaction& transaction, std::string_view table) {
    return std::stoll(transaction.RunSqlStatementReturningOneValue(
        "SELECT count(*) FROM " + std::string(table)));
}

// A conversation with one message and one action, last used at lastMessageUs.
int64_t AddConversation(Transaction& transaction, DatabaseHelper db, int64_t person,
                        std::string_view toolsHash, int64_t lastMessageUs) {
    TableHelpers::AssistantConversations conversations(db);
    TableHelpers::AssistantPromptSnapshots(db).SaveSnapshot(transaction, toolsHash, "s", "[]", "[]");
    const int64_t id = conversations.AddConversation(
        transaction, person, DbSchema::kAssistantTierMember, toolsHash, "s");
    conversations.StartTurn(transaction, id, lastMessageUs);
    TableHelpers::AssistantMessages(db).AddMessage(transaction, {
        .conversationId = id, .position = 1, .role = "user", .contentJson = "[]" });
    TableHelpers::AssistantActions(db).AddPendingAction(transaction, id, person, "tu", "tool", "{}", "{}");
    transaction.RunSqlStatement(
        "UPDATE assistant_prompt_snapshots SET last_used_us = $1 WHERE tools_hash = $2",
        std::to_string(lastMessageUs), toolsHash);
    return id;
}

TEST(AssistantRetentionTest, OldConversationsGoWithWhatOnlyTheyUsedAndRecentOnesStay) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RetentionOld", [&](Transaction& transaction) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        const int64_t person = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
        const int64_t nowUs = NowUs(transaction);
        // 30 days by default.
        const int64_t old = AddConversation(transaction, db, person, "old", nowUs - 30 * kDayUs - kHourUs);
        AddConversation(transaction, db, person, "shared", nowUs - 40 * kDayUs);
        const int64_t recent = AddConversation(
            transaction, db, person, "shared", nowUs - 30 * kDayUs + kHourUs);

        const RetentionResult result = RunAssistantRetention(transaction, db, *secrets);

        EXPECT_EQ(result.conversationsDeleted, 2);
        EXPECT_EQ(result.snapshotsDeleted, 1);
        TableHelpers::AssistantConversations conversations(db);
        EXPECT_TRUE(conversations.GetConversation(transaction, old).empty());
        EXPECT_FALSE(conversations.GetConversation(transaction, recent).empty());
        EXPECT_EQ(CountRows(transaction, DbSchema::kAssistantMessagesTable), 1);
        EXPECT_EQ(CountRows(transaction, DbSchema::kAssistantActionsTable), 1);
        TableHelpers::AssistantPromptSnapshots snapshots(db);
        EXPECT_TRUE(snapshots.GetSnapshot(transaction, "old", "s").empty());
        EXPECT_FALSE(snapshots.GetSnapshot(transaction, "shared", "s").empty())
            << "a live conversation still sends it";

        const RetentionResult again = RunAssistantRetention(transaction, db, *secrets);
        EXPECT_EQ(again.conversationsDeleted, 0);
        EXPECT_EQ(again.snapshotsDeleted, 0);
    });
}

TEST(AssistantRetentionTest, TheStudioSaysHowManyDays) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RetentionDays", [&](Transaction& transaction) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        const int64_t person = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
        AddConversation(transaction, db, person, "t", NowUs(transaction) - 8 * kDayUs);

        secrets->AddSecret(transaction, Secrets::kAssistantRetentionDays, "9");
        EXPECT_EQ(RunAssistantRetention(transaction, db, *secrets).conversationsDeleted, 0);
        secrets->AddSecret(transaction, Secrets::kAssistantRetentionDays, "7");
        EXPECT_EQ(RunAssistantRetention(transaction, db, *secrets).conversationsDeleted, 1);
    });
}

// A conversation starting right now in another transaction isn't visible here.
TEST(AssistantRetentionTest, ASnapshotUsedInTheLastDayStays) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RetentionFreshSnapshot", [&](Transaction& transaction) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        TableHelpers::AssistantPromptSnapshots(db).SaveSnapshot(transaction, "t", "s", "[]", "[]");
        EXPECT_EQ(RunAssistantRetention(transaction, db, *Secrets::Test::MakeTestSecretsHelper())
                      .snapshotsDeleted, 0);
    });
}

TEST(AssistantRetentionTest, MonthlyUsageAndNoticesStayAndOldDailyCountsGo) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RetentionUsage", [&](Transaction& transaction) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        const int64_t person = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
        const int64_t nowUs = NowUs(transaction);
        TableHelpers::AssistantUsage usage;
        usage.messages = 1;
        TableHelpers::AssistantUsageMonthly(db).Add(transaction, nowUs - 700 * kDayUs, "member", usage);
        TableHelpers::AssistantNoticeAcknowledgements notices(db);
        notices.Acknowledge(transaction, person, 1);
        transaction.RunSqlStatement("UPDATE assistant_notice_acknowledgements SET acknowledged_us = 1");
        TableHelpers::AssistantPersonUsageDaily daily(db);
        daily.AddMessage(transaction, person, nowUs - 63 * kDayUs, "member");
        daily.AddMessage(transaction, person, nowUs - 32 * kDayUs, "member");

        const RetentionResult result =
            RunAssistantRetention(transaction, db, *Secrets::Test::MakeTestSecretsHelper());

        EXPECT_EQ(result.personUsageDeleted, 1);
        EXPECT_EQ(daily.GetCounts(transaction, person, nowUs, 0).month, 1);
        EXPECT_EQ(CountRows(transaction, DbSchema::kAssistantUsageMonthlyTable), 1);
        EXPECT_TRUE(notices.HasAcknowledged(transaction, person, 1));
    });
}

TEST(AssistantRetentionTest, AVisitorsConversationIsKeptForSevenDaysAtMost) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RetentionVisitor", [&](Transaction& transaction) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        const int64_t nowUs = NowUs(transaction);
        const int64_t person = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
        AddConversation(transaction, db, person, "t", nowUs - 8 * kDayUs);
        TableHelpers::AssistantConversations conversations(db);
        const int64_t visitor = TableHelpers::AskerIdOfVisitor(
            TableHelpers::AssistantVisitors(db).Acknowledge(transaction, "k", "a", 1));
        const auto add = [&](int64_t lastMessageUs) {
            const int64_t id = conversations.AddConversation(
                transaction, visitor, DbSchema::kAssistantTierVisitor, "t", "s");
            conversations.StartTurn(transaction, id, lastMessageUs);
            return id;
        };
        const int64_t old = add(nowUs - 7 * kDayUs - kHourUs);
        const int64_t recent = add(nowUs - 7 * kDayUs + kHourUs);

        RetentionResult result = RunAssistantRetention(transaction, db, *secrets);

        EXPECT_EQ(result.visitorConversationsDeleted, 1);
        EXPECT_EQ(result.conversationsDeleted, 1) << "the member's is kept for 30 days";
        EXPECT_TRUE(conversations.GetConversation(transaction, old).empty());
        EXPECT_FALSE(conversations.GetConversation(transaction, recent).empty());

        // A studio that keeps everyone's for less keeps visitors' for less too.
        secrets->AddSecret(transaction, Secrets::kAssistantRetentionDays, "2");
        result = RunAssistantRetention(transaction, db, *secrets);
        EXPECT_EQ(result.visitorConversationsDeleted, 1);
        EXPECT_EQ(result.conversationsDeleted, 2);
    });
}

TEST(AssistantRetentionTest, AVisitorAndTheirCountsGoOnceTheirCookieHasRunOut) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RetentionVisitorGone", [&](Transaction& transaction) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        const int64_t nowUs = NowUs(transaction);
        TableHelpers::AssistantVisitors visitors(db);
        const int64_t gone = visitors.Acknowledge(transaction, "gone", "a", 1);
        transaction.RunSqlStatement("UPDATE assistant_visitors SET acknowledged_us = $1",
            std::to_string(nowUs - kVisitorKeptDays * kDayUs - kHourUs));
        const int64_t known = visitors.Acknowledge(transaction, "known", "a", 1);
        TableHelpers::AssistantVisitorUsageDaily usage(db);
        const std::string_view browser = DbSchema::kAssistantVisitorUsageDailyByBrowser;
        usage.AddMessage(transaction, browser, "known", nowUs - 63 * kDayUs);
        usage.AddMessage(transaction, browser, "known", nowUs - 32 * kDayUs);

        const RetentionResult result =
            RunAssistantRetention(transaction, db, *Secrets::Test::MakeTestSecretsHelper());

        EXPECT_EQ(result.visitorsDeleted, 1);
        EXPECT_EQ(result.visitorUsageDeleted, 1);
        EXPECT_TRUE(visitors.GetVisitor(transaction, gone).empty());
        EXPECT_FALSE(visitors.GetVisitor(transaction, known).empty());
        EXPECT_EQ(usage.GetCounts(transaction, browser, "known", nowUs, 0).month, 1);
    });
}

// The other thing that ends a conversation: its account is merged into another.
TEST(AssistantRetentionTest, MergingTwoPeopleDeletesTheDuplicatesConversations) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RetentionMerge", [&](Transaction& transaction) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        const int64_t kept = testDb.AddPerson(transaction, "keep@example.com", "K", "K", "h");
        const int64_t duplicate = testDb.AddPerson(transaction, "dupe@example.com", "D", "D", "h");
        const int64_t nowUs = NowUs(transaction);
        const int64_t mine = AddConversation(transaction, db, kept, "t", nowUs);
        const int64_t theirs = AddConversation(transaction, db, duplicate, "t", nowUs);
        TableHelpers::AssistantNoticeAcknowledgements notices(db);
        notices.Acknowledge(transaction, kept, 1);
        notices.Acknowledge(transaction, duplicate, 1);
        notices.Acknowledge(transaction, duplicate, 2);
        TableHelpers::AssistantPersonUsageDaily daily(db);
        daily.AddMessage(transaction, kept, 100, "member");
        daily.AddMessage(transaction, duplicate, 100, "member");
        daily.AddMessage(transaction, duplicate, 200, "member");

        PersonMerge::PersonMergeHelper merge(db, PersonMerge::PersonMergeRules::Framework());
        const PersonMerge::MergeResult preview = merge.Preview(transaction, kept, duplicate);
        const PersonMerge::MergeResult result = merge.Merge(transaction, kept, duplicate, std::nullopt);

        ASSERT_TRUE(result.Ok()) << result.message;
        EXPECT_EQ(preview.TotalDeleted(), result.TotalDeleted()) << "the preview promised the same";
        TableHelpers::AssistantConversations conversations(db);
        EXPECT_FALSE(conversations.GetConversation(transaction, mine).empty());
        EXPECT_TRUE(conversations.GetConversation(transaction, theirs).empty());
        EXPECT_EQ(CountRows(transaction, DbSchema::kAssistantMessagesTable), 1);
        EXPECT_EQ(CountRows(transaction, DbSchema::kAssistantActionsTable), 1);
        EXPECT_TRUE(notices.HasAcknowledged(transaction, kept, 2));
        // The messages of a day both sent some are added up, so the limits still
        // see all of them.
        EXPECT_EQ(daily.GetCounts(transaction, kept, 100, 0).day, 2);
        EXPECT_EQ(daily.GetCounts(transaction, kept, 200, 0).month, 3);
    });
}

TEST(AssistantRetentionTest, HowAConversationWentWrongIsKeptAsLongAsItIs) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RetentionTroubles", [&](Transaction& transaction) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        secrets->AddSecret(transaction, Secrets::kAssistantRetentionDays, "9");
        const int64_t person = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
        const int64_t nowUs = NowUs(transaction);
        const int64_t old = AddConversation(transaction, db, person, "t", nowUs - 10 * kDayUs);
        const int64_t recent = AddConversation(transaction, db, person, "t", nowUs - 8 * kDayUs);
        TableHelpers::AssistantConversationTroubles troubles;
        troubles.AddTrouble(transaction, old, DbSchema::kAssistantTroubleNoWords);
        troubles.AddTrouble(transaction, recent, DbSchema::kAssistantTroubleNoWords);

        RunAssistantRetention(transaction, db, *secrets);

        EXPECT_TRUE(troubles.GetTroubles(transaction, old).empty());
        EXPECT_EQ(troubles.GetTroubles(transaction, recent).size(), 1u);
        EXPECT_EQ(CountRows(transaction, DbSchema::kAssistantConversationTroublesTable), 1);
    });
}

}  // namespace
}  // namespace Assistant
