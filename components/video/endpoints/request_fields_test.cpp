#include "endpoints/request_fields.h"

#include <string>

#include <gtest/gtest.h>

namespace Endpoints::VideoRoutes {
namespace {

const Json::Value kBody = Json::Value::FromText(
    R"({"id":7,"zero":0,"text":"a","flag":true,"nothing":null,"list":[]})");

TEST(VideoRequestFieldsTest, ARequiredIdIsAWholeNumberFromOne) {
    crow::response resp;
    EXPECT_EQ(RequiredId(kBody, "id", resp), 7);
    EXPECT_EQ(resp.code, 200);
    for (const char* name : { "zero", "text", "nothing", "missing", "list" }) {
        crow::response refused;
        EXPECT_FALSE(RequiredId(kBody, name, refused).has_value()) << name;
        EXPECT_EQ(refused.code, 400) << name;
    }
}

TEST(VideoRequestFieldsTest, OptionalFieldsKeepTheirValueWhenLeftOut) {
    crow::response resp;
    std::string text = "before";
    std::optional<int64_t> number;
    bool flag = false;
    EXPECT_TRUE(OptionalText(kBody, "missing", text, resp));
    EXPECT_TRUE(OptionalText(kBody, "nothing", text, resp));
    EXPECT_EQ(text, "before");
    EXPECT_TRUE(OptionalNumber(kBody, "nothing", number, resp));
    EXPECT_FALSE(number.has_value());
    EXPECT_TRUE(OptionalFlag(kBody, "missing", flag, resp));
    EXPECT_FALSE(flag);
    EXPECT_TRUE(OptionalText(kBody, "text", text, resp));
    EXPECT_EQ(text, "a");
    EXPECT_TRUE(OptionalNumber(kBody, "id", number, resp));
    EXPECT_EQ(number, 7);
    EXPECT_TRUE(OptionalFlag(kBody, "flag", flag, resp));
    EXPECT_TRUE(flag);
    EXPECT_EQ(resp.code, 200);

    EXPECT_FALSE(OptionalText(kBody, "id", text, resp));
    EXPECT_EQ(resp.code, 400);
    crow::response notANumber;
    EXPECT_FALSE(OptionalNumber(kBody, "text", number, notANumber));
    EXPECT_EQ(notANumber.code, 400);
    crow::response notAFlag;
    EXPECT_FALSE(OptionalFlag(kBody, "id", flag, notAFlag));
    EXPECT_EQ(notAFlag.code, 400);
}

TEST(VideoRequestFieldsTest, TheAnswers) {
    EXPECT_EQ(IdAnswer(5).ToString(), R"({"id":5})");
    EXPECT_EQ(Conflict("Not now.").code, 409);
}

TEST(VideoRequestFieldsTest, ANumberInTheAddress) {
    const auto read = [](const std::string& url) {
        crow::request request;
        request.url_params = crow::query_string(url);
        return QueryNumber(request, "after", 3);
    };
    EXPECT_EQ(read("/a"), 3);
    EXPECT_EQ(read("/a?after=0"), 0);
    EXPECT_EQ(read("/a?after=123456789012345678"), 123456789012345678);
    for (const char* bad : { "/a?after=", "/a?after=-1", "/a?after=1.5", "/a?after=x",
             "/a?after=1234567890123456789" }) {
        EXPECT_FALSE(read(bad).has_value()) << bad;
    }
}

}  // namespace
}  // namespace Endpoints::VideoRoutes
