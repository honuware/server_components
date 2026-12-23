#include "business_logic/video/text_rules.h"

#include <string>

#include <gtest/gtest.h>

namespace Video {
namespace {

TEST(VideoTextRulesTest, CountsCharactersNotBytes) {
    EXPECT_EQ(CheckText("Señor's", 7, LineBreaks::Refused), TextProblem::None);
    EXPECT_EQ(CheckText("Señor's", 6, LineBreaks::Refused), TextProblem::TooLong);
    EXPECT_EQ(CheckText("", 0, LineBreaks::Refused), TextProblem::None);
}

TEST(VideoTextRulesTest, LineBreaksOnlyWhereTheyBelong) {
    EXPECT_EQ(CheckText("a\r\n\tb", 10, LineBreaks::Allowed), TextProblem::None);
    EXPECT_EQ(CheckText("a\nb", 10, LineBreaks::Refused), TextProblem::BadCharacter);
    EXPECT_EQ(CheckText(std::string("a\0b", 3), 10, LineBreaks::Allowed), TextProblem::BadCharacter);
    EXPECT_EQ(CheckText("a\x7f", 10, LineBreaks::Allowed), TextProblem::BadCharacter);
}

TEST(VideoTextRulesTest, RefusesWhatIsNotUtf8) {
    EXPECT_EQ(CheckText("\xF0\x9F\x98\x80", 1, LineBreaks::Refused), TextProblem::None);
    for (const char* bad : { "\xC3", "\xC0\xAF", "\xED\xA0\xBD", "\xF5\x80\x80\x80", "\xE0\x80\x80",
             "\xF0\x80\x80\x80", "\xF4\x90\x80\x80", "\x80", "\xC3(" }) {
        EXPECT_EQ(CheckText(bad, 10, LineBreaks::Allowed), TextProblem::BadCharacter);
    }
}

TEST(VideoTextRulesTest, TrimsTheEnds) {
    EXPECT_EQ(Trimmed(" \t a b \r\n"), "a b");
    EXPECT_EQ(Trimmed("  \n"), "");
    EXPECT_EQ(Trimmed("a"), "a");
}

}  // namespace
}  // namespace Video
