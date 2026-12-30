#include "business_logic/branding/site_settings_cache.h"

#include <chrono>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "util/secrets/site_settings_generation.h"

namespace Branding {
namespace {

using std::chrono::seconds;
using std::chrono::steady_clock;

// A clock the test moves by hand.
struct ManualClock {
    steady_clock::time_point now = steady_clock::time_point(seconds(1000));
    SiteSettingsCache::Clock Get() {
        return [this] { return now; };
    }
};

TEST(SiteSettingsCacheTest, HandsBackWhatWasStored) {
    ManualClock clock;
    SiteSettingsCache cache(seconds(60), 10, clock.Get());
    EXPECT_FALSE(cache.Find("site_info|a").has_value());
    cache.Store("site_info|a", Secrets::SiteSettingsGeneration(), {"body-a", "\"1\""});
    auto found = cache.Find("site_info|a");
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->body, "body-a");
    EXPECT_EQ(found->etag, "\"1\"");
}

TEST(SiteSettingsCacheTest, KeepsAPagesSourcesWithIt) {
    ManualClock clock;
    SiteSettingsCache cache(seconds(60), 10, clock.Get());
    cache.Store("page|a", Secrets::SiteSettingsGeneration(),
        {"body", "\"e\"", {{"https://styles.example"}, {"https://fonts.example"}}});
    auto found = cache.Find("page|a");
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->sources.styles, std::vector<std::string>{"https://styles.example"});
    EXPECT_EQ(found->sources.fonts, std::vector<std::string>{"https://fonts.example"});
}

TEST(SiteSettingsCacheTest, KeepsEachKeyApart) {
    ManualClock clock;
    SiteSettingsCache cache(seconds(60), 10, clock.Get());
    std::uint64_t generation = Secrets::SiteSettingsGeneration();
    cache.Store("site_info|a", generation, {"body-a", "\"a\""});
    cache.Store("site_info|b", generation, {"body-b", "\"b\""});
    EXPECT_EQ(cache.Find("site_info|a")->body, "body-a");
    EXPECT_EQ(cache.Find("site_info|b")->body, "body-b");
}

TEST(SiteSettingsCacheTest, ForgetsAnAnswerAfterSixtySeconds) {
    ManualClock clock;
    SiteSettingsCache cache(seconds(60), 10, clock.Get());
    cache.Store("k", Secrets::SiteSettingsGeneration(), {"body", "\"e\""});
    clock.now += seconds(59);
    EXPECT_TRUE(cache.Find("k").has_value());
    clock.now += seconds(1);
    EXPECT_FALSE(cache.Find("k").has_value());
}

TEST(SiteSettingsCacheTest, ForgetsEveryAnswerWhenASettingChanges) {
    ManualClock clock;
    SiteSettingsCache cache(seconds(60), 10, clock.Get());
    std::uint64_t generation = Secrets::SiteSettingsGeneration();
    cache.Store("a", generation, {"body-a", "\"a\""});
    cache.Store("b", generation, {"body-b", "\"b\""});
    Secrets::NoteSiteSettingsChanged();
    EXPECT_FALSE(cache.Find("a").has_value());
    EXPECT_FALSE(cache.Find("b").has_value());
}

// The caller reads the generation before building; a write during the build
// leaves what it stores already out of date.
TEST(SiteSettingsCacheTest, AnAnswerBuiltAcrossAChangeIsNotHandedBack) {
    ManualClock clock;
    SiteSettingsCache cache(seconds(60), 10, clock.Get());
    std::uint64_t before = Secrets::SiteSettingsGeneration();
    Secrets::NoteSiteSettingsChanged();
    cache.Store("k", before, {"body", "\"e\""});
    EXPECT_FALSE(cache.Find("k").has_value());
}

TEST(SiteSettingsCacheTest, NeverHoldsMoreThanItsLimit) {
    ManualClock clock;
    SiteSettingsCache cache(seconds(60), 3, clock.Get());
    std::uint64_t generation = Secrets::SiteSettingsGeneration();
    cache.Store("old", generation, {"x", "\"x\""});
    clock.now += seconds(61);
    cache.Store("a", generation, {"a", "\"a\""});
    cache.Store("b", generation, {"b", "\"b\""});
    // Full: the expired entry goes to make room.
    cache.Store("c", generation, {"c", "\"c\""});
    EXPECT_EQ(cache.Size(), 3u);
    EXPECT_TRUE(cache.Find("a").has_value());
    // Full of live entries: they all go.
    cache.Store("d", generation, {"d", "\"d\""});
    EXPECT_EQ(cache.Size(), 1u);
    EXPECT_TRUE(cache.Find("d").has_value());
    // Replacing a key that is already there never clears anything.
    cache.Store("d", generation, {"d2", "\"d2\""});
    EXPECT_EQ(cache.Find("d")->body, "d2");
}

TEST(SiteSettingsCacheTest, EtagIsQuotedAndFollowsTheBody) {
    std::string first = MakeEtag("{\"display_name\":\"A\"}");
    EXPECT_EQ(first.size(), 18u);
    EXPECT_EQ(first.front(), '"');
    EXPECT_EQ(first.back(), '"');
    EXPECT_EQ(first, MakeEtag("{\"display_name\":\"A\"}"));
    EXPECT_NE(first, MakeEtag("{\"display_name\":\"B\"}"));
}

TEST(SiteSettingsCacheTest, IfNoneMatchReadsTheHeaderTheWayHttpSays) {
    EXPECT_TRUE(IfNoneMatchMatches("\"abc\"", "\"abc\""));
    EXPECT_TRUE(IfNoneMatchMatches("\"x\", \"abc\"", "\"abc\""));
    EXPECT_TRUE(IfNoneMatchMatches("W/\"abc\"", "\"abc\""));
    EXPECT_TRUE(IfNoneMatchMatches("*", "\"abc\""));
    EXPECT_FALSE(IfNoneMatchMatches("", "\"abc\""));
    EXPECT_FALSE(IfNoneMatchMatches("\"abd\"", "\"abc\""));
    EXPECT_FALSE(IfNoneMatchMatches("abc", "\"abc\""));
}

}  // namespace
}  // namespace Branding
