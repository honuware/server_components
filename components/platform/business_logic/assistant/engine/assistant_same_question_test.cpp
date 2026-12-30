#include "business_logic/assistant/engine/assistant_same_question.h"

#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace Assistant {
namespace {

using Pairs = std::vector<std::pair<std::string, std::string>>;

void Expect(bool same, const Pairs& pairs) {
    for (const auto& [a, b] : pairs) {
        EXPECT_EQ(SameQuestion(a, b), same) << a << " | " << b;
        EXPECT_EQ(SameQuestion(b, a), same) << b << " | " << a;
    }
}

TEST(SameQuestionTest, TheSameWordsOrNearlySoAreTheSameQuestion) {
    Expect(true, {
        {"When is yoga on Saturday?", "when is yoga on saturday"},
        {"When is yoga on Saturday?", "Hi, WHEN is the yoga on Saturday?!"},
        {"Can you show me Caleb's massage availability?", "Show Caleb\xE2\x80\x99s massage availability"},
        {"Can you show me Caleb's massage availability?",
            "Caleb is a massage therapist. You can't look up his availability?"},
        {"Do you have parking?", "Is there parking?"},
        {"Book yoga tomorrow", "please book yoga tomorrow"},
        {"Show me yoga prices", "yoga\xE2\x80\x94prices?"},
        {"Show me yoga prices", "Hi, please show me yoga prices"},
        {"\xC2\xBF""Cu\xC3\xA1nto cuesta la clase?", "cu\xC3\xA1nto cuesta la clase"},
    });
}

TEST(SameQuestionTest, AnotherDayRoomNameOrThingIsAnother) {
    Expect(false, {
        {"When is yoga on Saturday?", "When is yoga on Sunday?"},
        {"When is yoga on Saturday?", "How much is yoga on Saturday?"},
        {"Is room 1 free from 1 to 2?", "Is room 2 free from 1 to 2?"},
        {"Cancel my yoga class booking on Tuesday", "Cancel my yoga class booking on Wednesday"},
        {"How do I check in?", "How do I check out?"},
        {"Is there parking?", "What does parking for the workshop on Saturday cost?"},
        {"Show me Caleb's massages", "Show me Maria's massages"},
        {"Is Jos\xC3\xA9 teaching?", "Is Jos\xC3\xA1 teaching?"},
    });
}

TEST(SameQuestionTest, WhatPeopleRepeatWithoutAskingIsnt) {
    Expect(false, {
        {"Yes", "Yes"},
        {"Yes please", "yes, please"},
        {"Thank you!", "Thank you!"},
        {"Main Gym", "Main Gym"},
        {"Main Gym", "Show me Main Gym"},
        {"Hi, Main Gym", "Hi, Main Gym"},
        {"Saturday at 10am", "Saturday at 10am"},
        {"Saturday", "Saturday?"},
        {"yes, book it", "yes, book it"},
        {"", ""},
        {"?", "?"},
        {"...", "What's on?"},
    });
}

TEST(SameQuestionTest, AnApostropheInsideANameStaysOut) {
    for (const char* name : {"O'Shea", "O\xE2\x80\x98Shea", "O\xE2\x80\x99Shea"}) {
        EXPECT_TRUE(SameQuestion(std::string("Is ") + name + " teaching?", "is oshea teaching?")) << name;
    }
    EXPECT_FALSE(SameQuestion("Is O'Shea teaching?", "Is O'Hara teaching?"));
}

}  // namespace
}  // namespace Assistant
