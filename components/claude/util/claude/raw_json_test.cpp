#include "util/claude/raw_json.h"

#include <gtest/gtest.h>

namespace Claude {
namespace {

TEST(RawJsonTest, IsJsonTakesOneWholeValue) {
    for (const char* good : {"{}", "[]", " [1, 2] ", R"("a")", "null", "-1.5e3", R"({"a":[{}]})"}) {
        EXPECT_TRUE(IsJson(good)) << good;
    }
    for (const char* bad : {"", " ", "{", "[1", "[] []", R"({"a"})", "abc", R"(["a)", "[1]x"}) {
        EXPECT_FALSE(IsJson(bad)) << bad;
    }
}

TEST(RawJsonTest, RawMemberKeepsTheTextAsItStands) {
    const std::string object = R"({ "a" : {"x":1.0,  "y":"}\"]"}, "b":[1 ,2],"c":null })";
    EXPECT_EQ(RawMember(object, "a"), R"({"x":1.0,  "y":"}\"]"})");
    EXPECT_EQ(RawMember(object, "b"), "[1 ,2]");
    EXPECT_EQ(RawMember(object, "c"), "null");
    EXPECT_FALSE(RawMember(object, "x"));  // only the object's own members
    EXPECT_FALSE(RawMember("[1]", "a"));
    EXPECT_FALSE(RawMember("{}", "a"));
}

TEST(RawJsonTest, RawElementsKeepsEachAsItStands) {
    const auto elements = RawElements(R"([ {"a": 1}, "x,]" ,3 ])");
    ASSERT_TRUE(elements);
    ASSERT_EQ(elements->size(), 3u);
    EXPECT_EQ((*elements)[0], R"({"a": 1})");
    EXPECT_EQ((*elements)[1], R"("x,]")");
    EXPECT_EQ((*elements)[2], "3");
    EXPECT_TRUE(RawElements("[]")->empty());
    EXPECT_FALSE(RawElements("{}"));
}

TEST(RawJsonTest, StringFromJsonReadsEscapes) {
    EXPECT_EQ(StringFromJson(R"("a\"\\\/\n\tb")"), "a\"\\/\n\tb");
    EXPECT_EQ(StringFromJson(R"("\u00e9")"), "\xC3\xA9");
    EXPECT_EQ(StringFromJson(R"("\ud83e\uddd8")"), "\xF0\x9F\xA7\x98");
    EXPECT_EQ(StringFromJson(R"("\ud83e!")"), "\xEF\xBF\xBD!");
    // PostgreSQL text can't hold a zero byte.
    EXPECT_EQ(StringFromJson(R"("a\u0000b")"), "a\xEF\xBF\xBD" "b");
    EXPECT_FALSE(StringFromJson("7"));
    EXPECT_FALSE(StringFromJson("null"));
}

TEST(RawJsonTest, JsonStringRoundTrips) {
    EXPECT_EQ(JsonString("plain"), R"("plain")");
    for (const std::string& text : {std::string("q\" b\\ n\n t\t"), std::string("\xF0\x9F\xA7\x98"),
             std::string("a\x01"), std::string()}) {
        EXPECT_TRUE(IsJson(JsonString(text)));
        EXPECT_EQ(StringFromJson(JsonString(text)), text);
    }
}

}  // namespace
}  // namespace Claude
