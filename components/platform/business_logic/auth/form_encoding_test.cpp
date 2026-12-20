#include "business_logic/auth/form_encoding.h"

#include <gtest/gtest.h>

namespace Auth {
namespace {

TEST(FormEncodingTest, ParsesPairsAndDecodesThem) {
    auto parsed = ParseFormEncoded("a=1&name=Pat+Lee&mail=pat%40example.com");
    EXPECT_EQ(parsed.at("a"), "1");
    EXPECT_EQ(parsed.at("name"), "Pat Lee");
    EXPECT_EQ(parsed.at("mail"), "pat@example.com");
}

TEST(FormEncodingTest, ALeadingQuestionMarkIsAllowed) {
    auto parsed = ParseFormEncoded("?code=abc&state=xyz");
    EXPECT_EQ(parsed.at("code"), "abc");
    EXPECT_EQ(parsed.at("state"), "xyz");
}

TEST(FormEncodingTest, TheFirstOfARepeatedNameWins) {
    auto parsed = ParseFormEncoded("state=first&state=second");
    EXPECT_EQ(parsed.at("state"), "first");
}

TEST(FormEncodingTest, ANameWithNoValueIsEmptyAndEmptyPairsAreSkipped) {
    auto parsed = ParseFormEncoded("flag&&other=1&");
    EXPECT_EQ(parsed.at("flag"), "");
    EXPECT_EQ(parsed.at("other"), "1");
    EXPECT_EQ(parsed.size(), 2u);
}

TEST(FormEncodingTest, BadPercentEncodingDropsOnlyThatPair) {
    auto parsed = ParseFormEncoded("bad=%zz&good=1");
    EXPECT_EQ(parsed.count("bad"), 0u);
    EXPECT_EQ(parsed.at("good"), "1");
}

TEST(FormEncodingTest, BuildAndParseRoundTrip) {
    const std::vector<std::pair<std::string, std::string>> pairs = {
        {"redirect_uri", "https://example.com/a?b=c&d=e"},
        {"scope", "openid email profile"},
        {"odd", "+ % & = é"},
    };
    auto parsed = ParseFormEncoded(BuildFormEncoded(pairs));
    for (const auto& [name, value] : pairs) {
        EXPECT_EQ(parsed.at(name), value) << name;
    }
}

}  // namespace
}  // namespace Auth
