#include "sql_util/stored_procedures/now_us.h"

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <string>

#include "test/src/util/database_test_helper.h"
#include "sql_util/database_access/database_util.h"
#include "sql_util/database_access/production_transaction_provider.h"
#include "util/clock.h"

namespace StoredProcedures {
namespace {

TEST(CreateNowUsTest, CreateNowUsBasic) {
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("CreateGetAdminAlertsInWindowBasic", [&](Transaction& transaction) {
        // Install the function
        CreateNowUs(transaction);

        // Call the function twice
        std::string val1Str = transaction.RunSqlStatementReturningOneValue("SELECT now_us()");
        std::string val2Str = transaction.RunSqlStatementReturningOneValue("SELECT now_us()");

        // Parse as microseconds since epoch
        int64_t v1 = std::stoll(val1Str);
        int64_t v2 = std::stoll(val2Str);

        // Both should be positive
        ASSERT_GT(v1, 0);
        ASSERT_GT(v2, 0);

        // And within one hour of each other
        constexpr int64_t kHourUs = 60LL * 60LL * 1000000LL;
        int64_t diff = (v2 >= v1) ? (v2 - v1) : (v1 - v2);
        ASSERT_LT(diff, kHourUs);
        });
}

constexpr int64_t kSecondUs = 1000000LL;
constexpr int64_t kDayUs = 86400LL * kSecondUs;

int64_t SystemNowUs() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

// 6b.2: the setting moves now_us() by its offset, and once a SET LOCAL of it
// has ended (an empty string), now_us() is the wall clock again.
TEST(NowUsTest, AddsTheClockOffsetSetting) {
    TestDatabaseUtil testDatabaseUtil;
    testDatabaseUtil.RunInTransaction("NowUsAddsTheClockOffsetSetting", [&](Transaction& transaction) {
        transaction.RunSqlStatementReturningOneValue(
            "SELECT set_config($1, $2, true)",
            std::string(kClockOffsetSetting), std::to_string(-30 * kDayUs));
        const int64_t moved = std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT now_us()"));
        EXPECT_LT(std::llabs(moved - (SystemNowUs() - 30 * kDayUs)), 60 * kSecondUs);

        transaction.RunSqlStatementReturningOneValue(
            "SELECT set_config($1, '', true)", std::string(kClockOffsetSetting));
        const int64_t back = std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT now_us()"));
        EXPECT_LT(std::llabs(back - SystemNowUs()), 60 * kSecondUs);
    });
}

// 6b.2: a process whose test clock runs opens connections that carry the
// offset (DatabaseHelperInit), so SQL's now_us() agrees with Util::NowUs().
TEST(NowUsTest, FollowsTheTestClockOnANewConnection) {
    TestDatabaseUtil testDatabaseUtil;
    const std::string databaseName = testDatabaseUtil.GetDatabaseHelper().GetDatabaseName();
    const int64_t savedOffsetUs = Util::TestClockOffsetUs();
    // 2028-02-29T12:00:00Z.
    const int64_t targetUs = 1835438400LL * kSecondUs;
    Util::SetTestClockOffsetUs(0);
    Util::SetTestClockOffsetUs(targetUs - Util::NowUs());

    int64_t sqlNowUs = 0;
    std::string error;
    try {
        DatabaseHelper databaseHelper = MakeProductionDatabaseHelper(databaseName);
        TransactionProviderPtr provider = MakeProductionTransactionProvider(databaseHelper);
        provider->RunInTransaction([&](Transaction& transaction) {
            sqlNowUs = std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT now_us()"));
        });
    } catch (const std::exception& e) {
        error = e.what();
    }
    const int64_t clockNowUs = Util::NowUs();
    Util::SetTestClockOffsetUs(savedOffsetUs);

    ASSERT_TRUE(error.empty()) << error;
    EXPECT_GE(sqlNowUs, targetUs);
    EXPECT_LT(std::llabs(sqlNowUs - clockNowUs), 60 * kSecondUs);
}

} // namespace
} // namespace StoredProcedures