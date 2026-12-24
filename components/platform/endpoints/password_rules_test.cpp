#include "password_rules.h"

#include <string>

#include <gtest/gtest.h>

#include "endpoints/endpoint_auth_helper.h"
#include "endpoints/endpoint_test_helper.h"
#include "endpoints/password_rules_test_util.h"
#include "endpoints/web_app.h"
#include "util/json_value.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"
#include "util/thread_pool.h"

namespace Endpoints {
namespace {

crow::response AskRules(EndpointTestHelper& endpointHelper) {
    crow::request req;
    req.method = crow::HTTPMethod::Get;
    req.url = "/api/password_rules";
    crow::response resp;
    endpointHelper.GetWebApp().GetApp().handle_full(req, resp);
    ThreadPool::GetInstance().Shutdown();
    return resp;
}

TEST(PasswordRulesTest, AnyoneIsToldTheStudiosRules) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PasswordRulesRoute", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        Endpoints::Test::UseRealPasswordRules(endpointHelper);

        crow::response resp = AskRules(endpointHelper);
        ASSERT_EQ(resp.code, 200) << resp.body;
        EXPECT_EQ(resp.get_header_value("Content-Type"), "application/json");
        EXPECT_EQ(resp.get_header_value("Cache-Control"), "no-cache");
        EXPECT_EQ(resp.get_header_value("Vary"), "X-Honuware-Site");
        const Json::Value rules = Json::Value::FromText(resp.body);
        EXPECT_EQ(rules.GetChildren().size(), 4u);
        EXPECT_EQ(rules["min_length"].Get<int64_t>(), 15);
        EXPECT_EQ(rules["max_length"].Get<int64_t>(), 128);
        EXPECT_FALSE(rules["require_mix"].Get<bool>());
        EXPECT_TRUE(rules["check_leaked"].Get<bool>());

        auto secrets = endpointHelper.GetSecretsHelper();
        secrets->AddSecretTest(Secrets::kAuthPasswordMinLength, "10");
        secrets->AddSecretTest(Secrets::kAuthPasswordRequireMix, "true");
        secrets->AddSecretTest(Secrets::kAuthPasswordCheckLeaked, "false");
        const Json::Value changed = Json::Value::FromText(AskRules(endpointHelper).body);
        EXPECT_EQ(changed["min_length"].Get<int64_t>(), 10);
        EXPECT_TRUE(changed["require_mix"].Get<bool>());
        EXPECT_FALSE(changed["check_leaked"].Get<bool>());
    });
}

TEST(PasswordRulesTest, MakePasswordPolicyUsesTheStudiosRulesAndTheRegisteredChecker) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PasswordRulesPolicy", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        auto leaks = Endpoints::Test::UseRealPasswordRules(endpointHelper);
        leaks->leaked = { "correct horse battery staple" };
        crow::request req;
        crow::response resp;
        EndpointAuthHelper endpointAuthHelper(endpointHelper.GetWebApp(), req, resp);
        endpointAuthHelper.InitializeTenantOnly();

        const Auth::PasswordPolicy policy = MakePasswordPolicy(endpointAuthHelper);
        EXPECT_EQ(policy.Check("violet harbour", {})->code, "too_short");
        EXPECT_EQ(policy.Check("correct horse battery staple", {})->code, "leaked");
        EXPECT_FALSE(policy.Check("violet harbour kettle", {}));
    });
}

TEST(PasswordRulesTest, PasswordRefusedSaysWhichFieldAndWhichRule) {
    const crow::response resp = PasswordRefused({ "too_long", "Use less." }, "new_password");
    EXPECT_EQ(resp.code, 400);
    const Json::Value refusal = Json::Value::FromText(resp.body);
    EXPECT_EQ(refusal["detail"].Get<std::string>(), "Use less.");
    EXPECT_EQ(refusal["field"].Get<std::string>(), "new_password");
    EXPECT_EQ(refusal["constraint"].Get<std::string>(), "too_long");
}

}  // namespace
}  // namespace Endpoints
