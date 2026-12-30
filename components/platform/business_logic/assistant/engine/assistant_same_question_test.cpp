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

// A chat that was answered well goes on like this.
TEST(SameQuestionTest, AQuestionThatOnlyAddsSomethingIsAnother) {
    Expect(false, {
        {"When are yoga classes?", "When are yoga classes on Saturday?"},
        {"When are yoga classes on Saturday?", "When are yoga classes on Saturday and Sunday?"},
        {"Can you show me Caleb's massage availability?",
            "Can you show me Caleb's massage availability on Friday?"},
        {"Is room 1 free from 1 to 2?", "Is room 1 free from 1 to 2 tomorrow?"},
        {"Show me yoga class prices", "Show me yoga class prices for members"},
        // Nor when the new word is in a sentence of its own.
        {"When are yoga classes?", "When are yoga classes? Saturday."},
        {"When are yoga classes?", "I mean yoga on Saturday. When are the classes?"},
        {"When are yoga classes?", "Yoga is a Saturday thing. When are the classes?"},
        {"When are yoga classes in room 1?", "Yoga is a room 1 class at 10. When are classes?"},
        {"Is Caleb's massage free?", "Is Caleb a massage therapist? Is he free?"},
    });
}

TEST(SameQuestionTest, SayingWhoOrWhatItIsAboutAddsNothing) {
    Expect(true, {
        {"Can you show me Caleb's massage availability?",
            "Caleb's a massage therapist. Show me his availability"},
        {"When does Flow yoga start?", "Flow is a yoga class! When does it start?"},
    });
}

TEST(SameQuestionTest, FromOneToAnotherIsntTheOtherWayRound) {
    Expect(false, {
        {"Move my class from Monday to Tuesday", "Move my class from Tuesday to Monday"},
        {"Is yoga after pilates today?", "Is pilates after yoga today?"},
        {"Swap Caleb for Maria tomorrow", "Swap Maria for Caleb tomorrow"},
    });
    Expect(true, {
        {"Move my class from Monday to Tuesday", "Please move the class from Monday to Tuesday"},
        {"Is yoga full on Saturday?", "Is Saturday yoga full?"},
    });
}

TEST(SameQuestionTest, AQuestionOfOnlyCommonWordsIsTheSameWordForWord) {
    Expect(true, {
        {"What's on?", "What's on?"},
        {"What's on?", "hi, what's on"},
        {"What can you do?", "What can you do?"},
        {"Any for me?", "any for me?"},
        {"Show me my bookings", "Show me my bookings"},
        {"Show me the schedule", "Can you show me the schedule?"},
    });
    Expect(false, {
        {"What's on?", "What can you do?"},
        {"What can you do?", "What can I do?"},
        {"Show me my bookings", "Show me my classes"},
        {"Hi?", "Hi?"},
        {"Yes?", "Yes?"},
        {"Book it", "Book it"},
        {"Cancel", "Cancel"},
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
