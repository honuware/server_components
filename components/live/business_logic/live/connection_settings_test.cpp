#include "business_logic/live/connection_settings.h"

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "business_logic/live/live_settings.h"
#include "business_logic/live/relay_credentials.h"
#include "sql_util/table_helpers/live_table_test_support.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/test_clock.h"
#include "util/secrets/secrets_helper_test_util.h"

namespace Live {
namespace {

TEST(ConnectionSettingsTest, TheRelayOnlyWithItsSecret) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ConnectionSettings", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, LiveTest::kStart);
        const auto secrets = Secrets::Test::MakeTestSecretsHelper();
        std::vector<IceServer> servers = IceServersFor(transaction, secrets, "guest-7");
        ASSERT_EQ(servers.size(), 1u);
        EXPECT_EQ(servers[0].url, kDefaultStunUrl);
        EXPECT_EQ(servers[0].username, "");

        secrets->AddSecretTest(kStunUrlSetting, "off");
        secrets->AddSecretTest(kRelayUrlSetting, "turn:turn.example.com:3478");
        EXPECT_TRUE(IceServersFor(transaction, secrets, "guest-7").empty());

        secrets->AddSecretTest(kRelaySharedSecretSetting, "north");
        secrets->AddSecretTest(kRelayCredentialSecondsSetting, "600");
        servers = IceServersFor(transaction, secrets, "guest-7");
        ASSERT_EQ(servers.size(), 1u);
        EXPECT_EQ(servers[0].url, "turn:turn.example.com:3478");
        const size_t colon = servers[0].username.find(':');
        EXPECT_EQ(servers[0].username.substr(colon), ":guest-7");
        // The clock runs on while the test does.
        EXPECT_NEAR(static_cast<double>(std::stoll(servers[0].username.substr(0, colon))),
            static_cast<double>(LiveTest::kStart / 1000000 + 600), 60.0);
        EXPECT_EQ(servers[0].credential, HmacSha1Base64("north", servers[0].username));
    });
}

}  // namespace
}  // namespace Live
