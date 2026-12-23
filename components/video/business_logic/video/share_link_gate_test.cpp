#include "business_logic/video/share_link_gate.h"

#include <string>

#include <gtest/gtest.h>

#include "sql_util/table_helpers/login_attempts.h"
#include "test/src/util/database_test_helper.h"
#include "util/secrets/secrets_helper_test_util.h"

namespace Video {
namespace {

constexpr const char* kIp = "203.0.113.7";

Secrets::Test::SecretsHelperTestPtr Settings() {
    return Secrets::Test::MakeTestSecretsHelper();
}

TEST(ShareLinkGateTest, RefusesAnAddressAfterTooManyFailures) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("GateDefault", [&](Transaction& transaction) {
        const ShareLinkGate gate(testDb.GetDatabaseHelper());
        for (int64_t i = 0; i < ShareLinkGate::kDefaultMaxFailuresPerIp; ++i) {
            EXPECT_TRUE(gate.Allows(transaction, nullptr, kIp)) << i;
            gate.RecordFailure(transaction, kIp);
        }
        EXPECT_FALSE(gate.Allows(transaction, nullptr, kIp));
        EXPECT_FALSE(gate.Allows(transaction, Settings(), kIp));
        EXPECT_TRUE(gate.Allows(transaction, nullptr, "203.0.113.8"));
        EXPECT_TRUE(gate.Allows(transaction, nullptr, ""));

        // Once they are older than the window they no longer count.
        transaction.RunSqlStatement(
            "UPDATE login_attempts SET attempted_at = attempted_at - $1::bigint",
            std::to_string(ShareLinkGate::kDefaultFailureWindowUs + 1000000));
        EXPECT_TRUE(gate.Allows(transaction, nullptr, kIp));
    });
}

TEST(ShareLinkGateTest, ItsCountIsItsOwn) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("GateKind", [&](Transaction& transaction) {
        const ShareLinkGate gate(testDb.GetDatabaseHelper());
        auto settings = Settings();
        settings->AddSecretTest(kShareLinkMaxFailuresPerIpSetting, "1");
        TableHelpers::LoginAttempts attempts(testDb.GetDatabaseHelper());
        attempts.RecordAttempt(transaction, "", kIp, "login", false);
        EXPECT_TRUE(gate.Allows(transaction, settings, kIp));
        gate.RecordFailure(transaction, kIp);
        EXPECT_FALSE(gate.Allows(transaction, settings, kIp));
        EXPECT_EQ(attempts.RecentFailureCountForIp(transaction, kIp, "login", 1000000000), 1);
    });
}

TEST(ShareLinkGateTest, AnUnreadableSettingFallsBackToTheDefault) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("GateSettings", [&](Transaction& transaction) {
        const ShareLinkGate gate(testDb.GetDatabaseHelper());
        for (int64_t i = 0; i < ShareLinkGate::kDefaultMaxFailuresPerIp; ++i) {
            gate.RecordFailure(transaction, kIp);
        }
        for (const char* value : { "", "lots", "0", "-5", "99999999999999999999999" }) {
            auto settings = Settings();
            settings->AddSecretTest(kShareLinkMaxFailuresPerIpSetting, value);
            settings->AddSecretTest(kShareLinkFailureWindowSetting, value);
            EXPECT_FALSE(gate.Allows(transaction, settings, kIp)) << value;
        }
        auto settings = Settings();
        settings->AddSecretTest(kShareLinkMaxFailuresPerIpSetting, "31");
        EXPECT_TRUE(gate.Allows(transaction, settings, kIp));
    });
}

}  // namespace
}  // namespace Video
