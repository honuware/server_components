#include "endpoints/console_route.h"

#include <string>

#include <gtest/gtest.h>

namespace Endpoints {
namespace {

TEST(ConsoleRouteTest, AnswersAreNeverCachedAndAProblemHasItsCode) {
    crow::response ok = ConsoleJson({{"a", Json::Value("b")}});
    EXPECT_EQ(ok.code, 200);
    EXPECT_NE(ok.get_header_value("Cache-Control").find("no-store"), std::string::npos);
    const crow::response problem = ConsoleProblem(
        429, "Too many.", "console_code_locked", {{"until", Json::Value("noon")}});
    EXPECT_EQ(problem.code, 429);
    const Json::Value json = Json::Value::FromText(problem.body);
    EXPECT_EQ(json["code"].Get<std::string>(), "console_code_locked");
    EXPECT_EQ(json["until"].Get<std::string>(), "noon");
}

TEST(ConsoleRouteTest, TextIsReadFromAJsonObjectAndNothingElse) {
    const auto read = [](const std::string& body) {
        crow::request request;
        request.body = body;
        return ConsoleBodyText(request, "code");
    };
    EXPECT_EQ(read(R"({"code":"123456"})"), "123456");
    for (const std::string& body : {std::string(), std::string("nonsense"), std::string("[]"),
             std::string(R"({"code":123456})"), std::string(R"({"code":{"a":"b"}})"),
             std::string(R"({"other":"1"})"),
             R"({"code":"1","x":")" + std::string(70'000, 'x') + "\"}"}) {
        EXPECT_EQ(read(body), "") << body.substr(0, 40);
    }
}

}  // namespace
}  // namespace Endpoints
