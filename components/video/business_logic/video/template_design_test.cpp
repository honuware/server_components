#include "business_logic/video/template_design.h"

#include <string>
#include <utility>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

namespace Video {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;

std::string Problem(const std::string& json) {
    return CheckTemplateDesign(Json::Value::FromText(json)).problem;
}

constexpr const char* kWholeDesign = R"({
  "version": 1, "size": {"width": 1920, "height": 1080}, "length_ms": 5000,
  "source": "clip", "clip": "open.mp4", "sting": "sting.mp3",
  "background": {"type": "gradient", "color": "#102030", "colors": ["#102030", "#A0B0C0FF"],
                 "angle": 45.5, "asset": "back.png"},
  "logo": {"asset": "logo.svg", "box": {"x": 0, "y": 10.5, "width": 200, "height": 100}},
  "fonts": {"title": "Inter"}, "colors": {"primary": "#ffffff"},
  "text_blocks": [{"field": "title", "box": {"x": -5, "y": 0, "width": 800, "height": 300},
    "align": "center", "font": "title", "color": "primary",
    "max_size": 96, "min_size": 40, "max_lines": 2}],
  "motion": [{"type": "fade", "start_ms": 0, "duration_ms": 400}],
  "made_with": {"anything": [1, null]}
})";

TEST(TemplateDesignTest, AWholeDesignIsGoodAndNamesItsAssets) {
    const TemplateDesignCheck check = CheckTemplateDesign(Json::Value::FromText(kWholeDesign));
    EXPECT_EQ(check.problem, "");
    EXPECT_THAT(check.assets, ElementsAre("back.png", "logo.svg", "open.mp4", "sting.mp3"));
}

TEST(TemplateDesignTest, OnlyTheVersionIsNeeded) {
    EXPECT_EQ(Problem(R"({"version":1})"), "");
    EXPECT_EQ(Problem(R"({"version":1,"size":null,"text_blocks":[]})"), "");
    for (const char* bad : { "{}", R"({"version":2})", R"({"version":0})", R"({"version":"1"})",
             R"({"version":null})", "[]", "3", "null", R"("text")" }) {
        EXPECT_NE(Problem(bad), "") << bad;
    }
}

TEST(TemplateDesignTest, EachKnownFieldHasItsType) {
    const std::vector<std::pair<std::string, std::string>> bad = {
        { R"("size":[1,2])", "size" },
        { R"("size":{"width":1920})", "size.height" },
        { R"("size":{"width":1920.5,"height":1080})", "size.width" },
        { R"("size":{"width":8,"height":1080})", "size.width" },
        { R"("size":{"width":1920,"height":99999})", "size.height" },
        { R"("length_ms":"5000")", "length_ms" },
        { R"("length_ms":-1)", "length_ms" },
        { R"("source":"stream")", "source" },
        { R"("clip":5)", "clip" },
        { R"("sting":{})", "sting" },
        { R"("background":"red")", "background" },
        { R"("background":{"type":"video"})", "background.type" },
        { R"("background":{"color":"red"})", "background.color" },
        { R"("background":{"colors":["#12345"]})", "background.colors" },
        { R"("background":{"colors":"#123456"})", "background.colors" },
        { R"("background":{"angle":"45"})", "background.angle" },
        { R"("background":{"asset":true})", "background.asset" },
        { R"("logo":[])", "logo" },
        { R"("logo":{"box":{"x":0,"y":0,"width":0,"height":5}})", "logo.box.width" },
        { R"("logo":{"box":{"x":0,"y":0,"width":5}})", "logo.box.height" },
        { R"("fonts":{"title":12})", "fonts" },
        { R"("colors":{"primary":"#GG0000"})", "colors.primary" },
        { R"("text_blocks":{})", "text_blocks" },
        { R"("text_blocks":["title"])", "text_blocks[0]" },
        { R"("text_blocks":[{"align":"left"}])", "text_blocks[0].field" },
        { R"("text_blocks":[{"field":"a"},{"field":"b","align":"middle"}])", "text_blocks[1].align" },
        { R"("text_blocks":[{"field":"a","max_lines":0}])", "text_blocks[0].max_lines" },
        { R"("text_blocks":[{"field":"a","max_size":10,"min_size":20}])", "text_blocks[0].min_size" },
        { R"("text_blocks":[{"field":"a","max_size":-1}])", "text_blocks[0].max_size" },
        { R"("motion":[{"type":"spin"}])", "motion[0].type" },
        { R"("motion":[{"type":"fade","start_ms":1.5}])", "motion[0].start_ms" },
    };
    for (const auto& [field, path] : bad) {
        EXPECT_THAT(Problem(R"({"version":1,)" + field + "}"), HasSubstr("design." + path)) << field;
    }
}

TEST(TemplateDesignTest, RefusesWhatIsTooBigOrCannotBeSaved) {
    EXPECT_THAT(Problem(R"({"version":1,"note":")" + std::string(kMaxTemplateDesignSize, 'a') + "\"}"),
        HasSubstr("too big"));
    EXPECT_THAT(Problem("{\"version\":1,\"note\":\"\xC3\"}"), HasSubstr("can't be saved"));
}

}  // namespace
}  // namespace Video
