#include "sql_util/table_helpers/assistant_notice_acknowledgements.h"

#include <gtest/gtest.h>

#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

TEST(AssistantNoticeAcknowledgementsTableTest, OnePersonsAnswerToOneVersion) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("NoticeAcknowledge", [&](Transaction& transaction) {
        const int64_t mine = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
        const int64_t other = testDb.AddPerson(transaction, "b@example.com", "B", "B", "h");
        AssistantNoticeAcknowledgements notices(testDb.GetDatabaseHelper());
        EXPECT_FALSE(notices.HasAcknowledged(transaction, mine, 1));

        notices.Acknowledge(transaction, mine, 1);

        EXPECT_TRUE(notices.HasAcknowledged(transaction, mine, 1));
        EXPECT_FALSE(notices.HasAcknowledged(transaction, mine, 2)) << "a new text asks again";
        EXPECT_FALSE(notices.HasAcknowledged(transaction, other, 1));
    });
}

TEST(AssistantNoticeAcknowledgementsTableTest, PressingAgainKeepsTheFirstTime) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("NoticeAgain", [&](Transaction& transaction) {
        const int64_t person = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
        AssistantNoticeAcknowledgements notices(testDb.GetDatabaseHelper());
        notices.Acknowledge(transaction, person, 1);
        transaction.RunSqlStatement("UPDATE assistant_notice_acknowledgements SET acknowledged_us = 5");

        notices.Acknowledge(transaction, person, 1);

        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                      "SELECT string_agg(acknowledged_us::text, ',') FROM assistant_notice_acknowledgements"),
                  "5");
    });
}

}  // namespace
}  // namespace TableHelpers
