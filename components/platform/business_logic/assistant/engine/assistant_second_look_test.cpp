#include "business_logic/assistant/engine/assistant_second_look.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/assistant/engine/assistant_prompt.h"

namespace Assistant {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::StartsWith;

TEST(SecondLookTest, TheRecordSaysWhoWroteWhatAndWhatCameBack) {
    const std::string record = RecordText({
        {Claude::Role::User, R"([{"type":"text","text":"Any \"mats\"?"}])"},
        {Claude::Role::System, R"([{"type":"text","text":"It is Monday."}])"},
        {Claude::Role::Assistant,
            R"([{"type":"thinking","thinking":"hm","signature":"s"},{"type":"tool_use","id":"t1","name":"things_find","input":{"text":"mat"}}])"},
        {Claude::Role::User, UserContent({{"t1", R"({"found":"mat"})", false}, {"t2", "no", true}}, "")},
        {Claude::Role::Assistant, R"([{"type":"text","text":"One mat."}])"},
    });
    EXPECT_EQ(record,
        "The person wrote: Any \"mats\"?\n"
        "The website noted: It is Monday.\n"
        "The helpdesk used things_find {\"text\":\"mat\"}\n"
        "It returned: {\"found\":\"mat\"}\n"
        "It was refused: no\n"
        "The helpdesk wrote: One mat.\n");
}

TEST(SecondLookTest, ALongRecordLosesItsOldestLinesAndSaysSo) {
    std::vector<Claude::Message> messages;
    for (const char* text : {"first", "second", "third"}) {
        messages.push_back({Claude::Role::User, TextContent({text})});
    }
    const std::string last = "The person wrote: third";
    EXPECT_EQ(RecordText(messages, last.size()), "(Earlier lines are left out.)\n" + last + "\n");
    EXPECT_THAT(RecordText(messages), StartsWith("The person wrote: first"));
}

TEST(SecondLookTest, OneLongResultIsCutAndDoesntPushTheQuestionOut) {
    const std::string record = RecordText({
        {Claude::Role::User, TextContent({"Who owes?"})},
        {Claude::Role::User, UserContent({{"t1", std::string(3 * kLongestRecordBytes, 'x'), false}}, "")},
    });
    EXPECT_THAT(record, HasSubstr("Who owes?"));
    EXPECT_THAT(record, HasSubstr("(the rest is left out)"));
    EXPECT_LT(record.size(), kLongestRecordBytes);
}

TEST(SecondLookTest, TheRequestHasTheRecordTheCardAndTheAnswerAndNoTools) {
    SecondLook look;
    look.studioName = "Test Studio";
    look.knowledge = "Opens at 9.";
    look.toolNames = {"things_find"};
    // A placeholder somebody typed is their word.
    look.messages = {{Claude::Role::User, TextContent({"{answer} {studio_name}"})}};
    look.answer = "It costs {record} dollars.";
    Claude::MessagesRequest request = SecondLookRequest(look);
    EXPECT_TRUE(request.toolsJson.empty());
    ASSERT_EQ(request.system.size(), 2u);
    EXPECT_THAT(request.system[0].text, HasSubstr("Test Studio's website"));
    EXPECT_THAT(request.system[1].text, HasSubstr("Opens at 9."));
    ASSERT_EQ(request.messages.size(), 1u);
    const std::string asked = request.messages[0].contentJson;
    EXPECT_THAT(asked, HasSubstr("The person wrote: {answer} {studio_name}"));
    EXPECT_THAT(asked, HasSubstr("It costs {record} dollars."));
    EXPECT_THAT(asked, HasSubstr("things_find"));
    EXPECT_THAT(asked, Not(HasSubstr("card_shown")));

    look.card = R"({"title":"Close 1 class"})";
    EXPECT_THAT(SecondLookRequest(look).messages[0].contentJson, HasSubstr("Close 1 class"));
}

TEST(SecondLookTest, OnlyLinesOfTheListAreWhatDoesntHold) {
    EXPECT_THAT(NotHeld("NONE"), IsEmpty());
    EXPECT_THAT(NotHeld(""), IsEmpty());
    EXPECT_THAT(NotHeld("| WRONG\n\"at 9\" | it isn't WRONG | HOLDS"), IsEmpty());
    EXPECT_THAT(NotHeld("Two:\n\"5 dollars\" | it's 6 | WRONG\r\n\"at 9\" | it says 9 | HOLDS\n\n\"tomorrow\" | nothing | **NOT SAID**."),
        ElementsAre("\"5 dollars\" | it's 6", "\"tomorrow\" | nothing"));
}

TEST(SecondLookTest, TheModelIsToldWhatToPutRightAndThatThePersonDidntSayIt) {
    const std::string told = PutRightText({"one", "two"});
    EXPECT_THAT(told, StartsWith("(A note from the website, not from the person.)"));
    EXPECT_THAT(told, HasSubstr("\n- one\n- two\n"));
}

}  // namespace
}  // namespace Assistant
