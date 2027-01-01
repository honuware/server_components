#include "business_logic/assistant/engine/assistant_text.h"

#include <gtest/gtest.h>

namespace Assistant {
namespace {

TEST(AssistantTextTest, CountsAndCutsWholeCharacters) {
    const std::string text = "a\xC3\xA9\xF0\x9F\x98\x80z";  // a, e acute, an emoji, z
    EXPECT_EQ(CharacterCount(text), 4u);
    EXPECT_EQ(FirstCharacters(text, 3), "a\xC3\xA9\xF0\x9F\x98\x80");
    EXPECT_EQ(FirstCharacters(text, 4), text);
    EXPECT_EQ(FirstCharacters(text, 0), "");
    EXPECT_EQ(LastCharacters(text, 2), "\xF0\x9F\x98\x80z");
    EXPECT_EQ(LastCharacters(text, 3), "\xC3\xA9\xF0\x9F\x98\x80z");
    EXPECT_EQ(LastCharacters(text, 9), text);
    EXPECT_EQ(LastCharacters(text, 0), "");
    EXPECT_EQ(CharacterCount(""), 0u);
}

TEST(AssistantTextTest, BlankIsNothingToRead) {
    EXPECT_TRUE(IsBlank(""));
    EXPECT_TRUE(IsBlank(" \t\r\n"));
    EXPECT_FALSE(IsBlank(" a "));
}

}  // namespace
}  // namespace Assistant
