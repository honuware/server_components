#include "endpoints/console_code.h"

#include <string>

#include <gtest/gtest.h>

#include "endpoints/console_test_helper.h"

namespace Endpoints {
namespace {

TEST(ConsoleCodeTest, SettingUpOpensTheConsoleAndShowsTheRecoveryCodesOnce) {
    WithConsole("ConsoleCodeSetUp", [](ConsoleDeployment& server) {
        server.SignInAdmin("platform", "admin@example.com");
        auto status = server.Get("platform", "platform/console");
        ASSERT_EQ(status.code, 200) << status.body;
        EXPECT_FALSE(status.json["set_up"].Get<bool>());
        EXPECT_FALSE(status.json["open"].Get<bool>());
        EXPECT_EQ(server.Post("platform", "platform/console/check",
            server.CodeBody("123456")).Problem(), "console_code_not_set_up");

        const auto started = server.Post("platform", "platform/console/start");
        ASSERT_EQ(started.code, 200) << started.body;
        EXPECT_NE(started.json["address"].Get<std::string>().find("Site%20platform"),
            std::string::npos) << started.body;
        server.authenticatorKey =
            Console::FromBase32(started.json["key"].Get<std::string>()).value();
        EXPECT_EQ(server.Post("platform", "platform/console/confirm",
            server.CodeBody("nope")).Problem(), "console_code_wrong");
        const auto confirmed = server.Post(
            "platform", "platform/console/confirm", server.CodeBody(server.CodeNow()));
        ASSERT_EQ(confirmed.code, 200) << confirmed.body;
        EXPECT_EQ(confirmed.json["recovery_codes"].GetArray().size(), 10u);

        status = server.Get("platform", "platform/console");
        EXPECT_TRUE(status.json["set_up"].Get<bool>());
        EXPECT_TRUE(status.json["open"].Get<bool>());
        EXPECT_EQ(status.json["recovery_codes_left"].Get<int64_t>(), 10);
        EXPECT_FALSE(status.json.HasChild("recovery_codes", nullptr));
        EXPECT_EQ(server.Post("platform", "platform/console/start").Problem(),
            "console_code_set_up");
        EXPECT_EQ(server.Post("platform", "platform/console/confirm",
            server.CodeBody(server.CodeNow(1))).Problem(), "console_code_set_up");
    });
}

TEST(ConsoleCodeTest, ACodeOpensANewSessionOnceAndFiveWrongLock) {
    WithConsole("ConsoleCodeCheck", [](ConsoleDeployment& server) {
        server.SignInOperator();
        server.platformTxn.RunSqlStatement("DELETE FROM operator_sessions");
        EXPECT_EQ(server.Post("platform", "platform/console/recovery_codes").Problem(),
            "console_code_needed");
        const std::string code = server.CodeNow(1);   // this one's was used to set up
        const auto right = server.Post("platform", "platform/console/check", server.CodeBody(code));
        ASSERT_EQ(right.code, 200) << right.body;
        EXPECT_GT(right.json["open_until_us"].Get<int64_t>(), Util::NowUs());
        EXPECT_FALSE(right.json.HasChild("recovery_codes", nullptr));

        const auto fresh = server.Post("platform", "platform/console/recovery_codes");
        ASSERT_EQ(fresh.code, 200) << fresh.body;
        EXPECT_EQ(fresh.json["recovery_codes"].GetArray().size(), 10u);

        const auto again = server.Post("platform", "platform/console/check", server.CodeBody(code));
        EXPECT_EQ(again.code, 400);
        EXPECT_EQ(again.Problem(), "console_code_wrong");
        for (int i = 0; i < 3; ++i) {
            EXPECT_EQ(server.Post("platform", "platform/console/check").code, 400);
        }
        const auto locked = server.Post("platform", "platform/console/check");
        EXPECT_EQ(locked.code, 429);
        EXPECT_EQ(locked.Problem(), "console_code_locked");
        EXPECT_GT(locked.json["locked_until_us"].Get<int64_t>(), Util::NowUs());
        EXPECT_FALSE(server.Get("platform", "platform/console").json["locked_until_us"].IsNull());
    });
}

}  // namespace
}  // namespace Endpoints
