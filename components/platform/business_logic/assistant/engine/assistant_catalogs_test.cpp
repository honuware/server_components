#include "business_logic/assistant/engine/assistant_catalogs.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/assistant/engine/assistant_engine_test_util.h"

namespace Assistant {
namespace {

using ::testing::HasSubstr;
using ::testing::Not;

TEST(AssistantCatalogsTest, EachPersonGetsTheirOwnPagesAndForms) {
    const AssistantCatalogs all = Assistant::Test::MakeCatalogs();
    const AssistantCatalogs member = all.For({});
    EXPECT_NE(member.FindRoute("booking"), nullptr);
    EXPECT_EQ(member.FindRoute("reports"), nullptr);
    EXPECT_NE(member.FindForm("booking_note"), nullptr);
    EXPECT_EQ(member.FindForm("report_filter"), nullptr) << "its page isn't theirs";
    EXPECT_THAT(member.ToJson().ToString(), Not(HasSubstr("report")));

    const AssistantCatalogs manager = all.For({"view_reports"});
    EXPECT_NE(manager.FindForm("report_filter"), nullptr);
    const std::string json = manager.ToJson().ToString();
    EXPECT_THAT(json, HasSubstr(R"({"in":"path","name":"id","required":true,"type":"id"})"));
    EXPECT_THAT(json, HasSubstr(R"("choices":["small","large"])"));
    EXPECT_THAT(json, HasSubstr("export-button"));
}

TEST(AssistantCatalogsTest, ValuesFitTheirTypes) {
    const auto fits = [](ValueType type, const char* text) {
        return FitsType({"x", type, {"small"}}, text);
    };
    EXPECT_TRUE(fits(ValueType::Id, "42"));
    EXPECT_FALSE(fits(ValueType::Id, "-1"));
    EXPECT_FALSE(fits(ValueType::Id, "4/../5"));
    EXPECT_TRUE(fits(ValueType::Number, "-3"));
    EXPECT_FALSE(fits(ValueType::Number, "-"));
    EXPECT_TRUE(fits(ValueType::Date, "2028-02-29"));
    EXPECT_FALSE(fits(ValueType::Date, "2026-02-29"));
    EXPECT_FALSE(fits(ValueType::Date, "2026-13-01"));
    EXPECT_TRUE(fits(ValueType::Time, "23:59"));
    EXPECT_FALSE(fits(ValueType::Time, "24:00"));
    EXPECT_TRUE(fits(ValueType::Flag, "true"));
    EXPECT_FALSE(fits(ValueType::Flag, "yes"));
    EXPECT_TRUE(fits(ValueType::Choice, "small"));
    EXPECT_FALSE(fits(ValueType::Choice, "huge"));
    EXPECT_TRUE(fits(ValueType::Text, "anything"));
    EXPECT_FALSE(FitsType({"x", ValueType::Text, {}}, std::string(201, 'a')));
}

TEST(AssistantCatalogsTest, ThePathIsBuiltFromCheckedValues) {
    const AssistantCatalogs catalogs = Assistant::Test::MakeCatalogs();
    const CatalogRoute& booking = *catalogs.FindRoute("booking");
    std::string problem;
    EXPECT_EQ(BuildPath(*catalogs.FindRoute("home"), {}, &problem), "/");
    EXPECT_EQ(BuildPath(booking, {{"id", "7"}, {"day", "2026-12-29"}, {"forPersonId", "3"}}, &problem),
        "/bookings/7?day=2026-12-29");
    EXPECT_EQ(BuildPath(booking, {}, &problem), std::nullopt);
    EXPECT_THAT(problem, HasSubstr("needs id"));
    EXPECT_EQ(BuildPath(booking, {{"id", "seven"}}, &problem), std::nullopt);
    EXPECT_EQ(BuildPath(booking, {{"id", "7"}, {"admin", "1"}}, &problem), std::nullopt);
    EXPECT_THAT(problem, HasSubstr("doesn't take admin"));

    CatalogRoute tag;
    tag.name = "tag";
    tag.path = "/tags/:name";
    tag.parameters = {{{"name", ValueType::Text, {}}, CatalogParameter::Place::Path, true}};
    EXPECT_EQ(BuildPath(tag, {{"name", "a/b c?"}}, &problem), "/tags/a%2Fb%20c%3F");
    EXPECT_EQ(BuildPath(tag, {{"name", ".."}}, &problem), std::nullopt);
}

TEST(AssistantCatalogsTest, APageSaysWhatItNeedsAndWhereToGetIt) {
    const AssistantCatalogs catalogs = Assistant::Test::MakeCatalogs();
    const CatalogRoute& booking = *catalogs.FindRoute("booking");
    EXPECT_EQ(NeedsText(*catalogs.FindRoute("home")), "");
    EXPECT_EQ(NeedsText(booking), "booking needs id (which booking, from things_find)")
        << "and not the day, which it can do without";
    std::string problem;
    EXPECT_EQ(BuildPath(booking, {{"day", "2026-12-29"}}, &problem), std::nullopt);
    EXPECT_EQ(problem,
        "booking needs id: which booking. Call things_find to get it, then open the page again.");
    EXPECT_EQ(BuildPath(booking, {{"id", "Caleb"}}, &problem), std::nullopt);
    EXPECT_THAT(problem, HasSubstr("Call things_find"));
    EXPECT_EQ(BuildPath(booking, {{"id", "7"}, {"day", "soon"}}, &problem), std::nullopt);
    EXPECT_THAT(problem, Not(HasSubstr("things_find"))) << "an id tool has no days";

    // Under a wrong name, or beside another value that's wrong, it's still missing.
    const std::string needsId =
        "booking needs id: which booking. Call things_find to get it, then open the page again.";
    EXPECT_EQ(BuildPath(booking, {{"booking", "massage"}}, &problem), std::nullopt);
    EXPECT_EQ(problem, "booking doesn't take booking. " + needsId);
    EXPECT_EQ(BuildPath(booking, {{"day", "soon"}}, &problem), std::nullopt);
    EXPECT_EQ(problem, "day isn't a date booking takes. " + needsId);
    EXPECT_EQ(BuildPath(booking, {{"id", "7"}, {"booking", "massage"}}, &problem), std::nullopt);
    EXPECT_EQ(problem, "booking doesn't take booking");

    // Values that aren't in the address, and a site that names no tool.
    CatalogRoute desk;
    desk.name = "desk";
    desk.path = "/desk/:id";
    desk.parameters = {{{"id", ValueType::Id, {}}, CatalogParameter::Place::Path, true},
        {{"person", ValueType::Id, {}}, CatalogParameter::Place::State, true, "", "people_find"}};
    EXPECT_EQ(NeedsText(desk), "desk needs id and person (from people_find)");
    EXPECT_EQ(BuildPath(desk, {}, &problem), std::nullopt);
    EXPECT_EQ(problem, "desk needs id. Look it up with a tool, then open the page again.");
    EXPECT_EQ(BuildPath(desk, {{"id", "7"}}, &problem), std::nullopt);
    EXPECT_EQ(problem, "desk needs person. Call people_find to get it, then open the page again.");
}

TEST(AssistantCatalogsTest, ARouteKnowsItsOwnAddresses) {
    const AssistantCatalogs catalogs = Assistant::Test::MakeCatalogs();
    const CatalogRoute& booking = *catalogs.FindRoute("booking");
    EXPECT_TRUE(MatchesRoute(booking, "/bookings/7?day=x#top"));
    EXPECT_FALSE(MatchesRoute(booking, "/bookings/seven"));
    EXPECT_FALSE(MatchesRoute(booking, "/bookings"));
    EXPECT_FALSE(MatchesRoute(booking, "bookings/7"));
    EXPECT_TRUE(MatchesRoute(*catalogs.FindRoute("home"), "/"));
}

TEST(AssistantCatalogsTest, ARouteKnowsAnAddressBuildPathEncoded) {
    CatalogRoute tag;
    tag.name = "tag";
    tag.path = "/tags/:name";
    tag.parameters = {
        {{"name", ValueType::Choice, {"Hot Yoga", "a/b c?", "50%", "a+b"}}, CatalogParameter::Place::Path, true}};
    for (const std::string& name : tag.parameters[0].value.choices) {
        const std::optional<std::string> path = BuildPath(tag, {{"name", name}}, nullptr);
        ASSERT_TRUE(path) << name;
        EXPECT_TRUE(MatchesRoute(tag, *path)) << *path;
    }
    EXPECT_TRUE(MatchesRoute(tag, "/tags/a+b")) << "a browser may leave a + as it is";
    EXPECT_FALSE(MatchesRoute(tag, "/tags/Cold%20Yoga"));
    for (const char* broken : {"/tags/50%", "/tags/50%2", "/tags/50%zz"}) {
        EXPECT_FALSE(MatchesRoute(tag, broken)) << broken;
    }
}

}  // namespace
}  // namespace Assistant
