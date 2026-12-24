#include "business_logic/assistant/visitor/assistant_visitor_prompt.h"

#include <set>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

namespace Assistant {
namespace {

using ::testing::HasSubstr;
using ::testing::Not;

TEST(AssistantVisitorPromptTest, TheRulesAreAVisitorsOwn) {
    const std::string rules = VisitorRulesText("Test {form} Studio", {"contact_us", "contact"});
    EXPECT_THAT(rules, HasSubstr("helpdesk on the website of Test {form} Studio."));
    EXPECT_THAT(rules, HasSubstr("The visitor isn't signed in."));
    EXPECT_THAT(rules, HasSubstr("You never book, hold, buy"));
    EXPECT_THAT(rules, HasSubstr("You know nothing about any person"));
    // What only someone signed in has.
    for (const char* other : { "(confirm)", "signed in to this website", "act for the person" }) {
        EXPECT_THAT(rules, Not(HasSubstr(other)));
    }
    for (const char* unfilled : { "{studio_name}", "{hand_off}", "{route}" }) {
        EXPECT_THAT(rules, Not(HasSubstr(unfilled)));
    }
}

TEST(AssistantVisitorPromptTest, AQuestionItCantAnswerGoesToTheFormOrTheContactDetails) {
    const std::string form = VisitorRulesText("S", {"contact_us", "contact"});
    EXPECT_THAT(form, HasSubstr("open contact with page_open, then fill in contact_us with page_fill_form"));
    EXPECT_THAT(form, HasSubstr("send it themselves"));
    const std::string none = VisitorRulesText("S", {});
    EXPECT_THAT(none, HasSubstr("give the studio's contact details"));
    EXPECT_THAT(none, Not(HasSubstr("page_fill_form")));
}

TEST(AssistantVisitorPromptTest, TheNoticeSaysWhatIsKeptAndWhereItGoes) {
    const std::string notice = VisitorNoticeText("Helper", "S", 7, Claude::Source::Bedrock);
    EXPECT_THAT(notice, HasSubstr("Helper is an AI assistant for S"));
    EXPECT_THAT(notice, HasSubstr("Amazon Bedrock"));
    EXPECT_THAT(notice, HasSubstr("kept for 7 days"));
    EXPECT_THAT(notice, HasSubstr("a cookie in your browser for up to 62 days"));
    EXPECT_THAT(notice, HasSubstr("can't book"));
    EXPECT_THAT(notice, Not(HasSubstr("{")));
    EXPECT_THAT(VisitorNoticeText("H", "S", 1, Claude::Source::ClaudeApi), HasSubstr("sent to Anthropic"));
    EXPECT_THAT(VisitorNoticeText("H", "S", 1, Claude::Source::StandIn),
        HasSubstr("stays on this website's server. Conversations are kept for 1 day,"));
}

TEST(AssistantVisitorPromptTest, ANewPlaceForMessagesIsANewNotice) {
    const std::set<int> versions = {VisitorNoticeVersion(Claude::Source::StandIn),
        VisitorNoticeVersion(Claude::Source::Bedrock),
        VisitorNoticeVersion(Claude::Source::ClaudePlatformAws),
        VisitorNoticeVersion(Claude::Source::ClaudeApi)};
    EXPECT_EQ(versions.size(), 4u);
}

TEST(AssistantVisitorPromptTest, TheOpeningSaysNobodyIsSignedIn) {
    EXPECT_THAT(VisitorOpeningText(), HasSubstr("isn't signed in"));
}

}  // namespace
}  // namespace Assistant
