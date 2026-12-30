#include "sql_util/table_helpers/assistant_conversation_troubles.h"

#include <exception>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "db_schema/assistant_tables.h"
#include "sql_util/table_helpers/assistant_conversations.h"
#include "sql_util/table_helpers/people.h"
#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

TEST(AssistantConversationTroublesTableTest, EachIsKeptOnceInTheOrderItHappenedAndGoesWithThePerson) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ConversationTroubles", [&](Transaction& transaction) {
        const int64_t person = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
        AssistantConversations conversations(testDb.GetDatabaseHelper());
        const int64_t one = conversations.AddConversation(transaction, person, "member", "t", "s");
        const int64_t other = conversations.AddConversation(transaction, person, "member", "t", "s");
        AssistantConversationTroubles troubles;
        EXPECT_THAT(troubles.GetTroubles(transaction, one), IsEmpty());

        troubles.AddTrouble(transaction, one, DbSchema::kAssistantTroubleOutOfTime);
        troubles.AddTrouble(transaction, one, DbSchema::kAssistantTroubleAskedAgain);
        troubles.AddTrouble(transaction, one, DbSchema::kAssistantTroubleOutOfTime);
        troubles.AddTrouble(transaction, other, DbSchema::kAssistantTroubleNoWords);

        EXPECT_THAT(troubles.GetTroubles(transaction, one), ElementsAre("out_of_time", "asked_again"));
        EXPECT_THAT(troubles.GetTroubles(transaction, other), ElementsAre("no_words"));
        People(testDb.GetDatabaseHelper()).DeletePerson(transaction, person);
        EXPECT_THAT(troubles.GetTroubles(transaction, one), IsEmpty());
    });
}

TEST(AssistantConversationTroublesTableTest, OneNobodyDefinedIsRefused) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ConversationTroublesCheck", [&](Transaction& transaction) {
        const int64_t person = testDb.AddPerson(transaction, "a@example.com", "A", "A", "h");
        const int64_t id = AssistantConversations(testDb.GetDatabaseHelper())
            .AddConversation(transaction, person, "member", "t", "s");
        EXPECT_THROW(AssistantConversationTroubles().AddTrouble(transaction, id, "their words"),
            std::exception);
    });
}

}  // namespace
}  // namespace TableHelpers
