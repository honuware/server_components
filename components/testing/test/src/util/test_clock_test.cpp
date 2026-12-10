#include "test/src/util/test_clock.h"

#include <chrono>
#include <cstdlib>
#include <stdexcept>
#include <string>

#include <gtest/gtest.h>

#include "test/src/util/database_test_helper.h"
#include "util/clock.h"

namespace {

constexpr int64_t kSecondUs = 1000000LL;
// 2027-11-07T08:59:00Z: a minute before Pacific time falls back.
constexpr int64_t kFallBackMinuteBeforeUs = 1825577940LL * kSecondUs;

int64_t SystemNowUs() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

int64_t SqlNowUs(Transaction& transaction) {
    return std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT now_us()"));
}

TEST(ScopedTestClockTest, MovesBothClocksAndPutsThemBack) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ScopedTestClockMovesBothClocks", [&](Transaction& transaction) {
        {
            ScopedTestClock clock(transaction, kFallBackMinuteBeforeUs);

            const int64_t cppNow = Util::NowUs();
            const int64_t sqlNow = SqlNowUs(transaction);
            EXPECT_GE(cppNow, kFallBackMinuteBeforeUs);
            EXPECT_LT(cppNow, kFallBackMinuteBeforeUs + 30 * kSecondUs);
            EXPECT_GE(sqlNow, kFallBackMinuteBeforeUs);
            EXPECT_LT(sqlNow, kFallBackMinuteBeforeUs + 30 * kSecondUs);
        }

        EXPECT_EQ(Util::TestClockOffsetUs(), 0);
        EXPECT_LT(std::llabs(Util::NowUs() - SystemNowUs()), 5 * kSecondUs);
        EXPECT_LT(std::llabs(SqlNowUs(transaction) - SystemNowUs()), 60 * kSecondUs);
    });
}

TEST(ScopedTestClockTest, TakesAnIso8601Time) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ScopedTestClockTakesAnIso8601Time", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, "2027-11-07T01:59:00-07:00");

        const int64_t sqlNow = SqlNowUs(transaction);
        EXPECT_GE(sqlNow, kFallBackMinuteBeforeUs);
        EXPECT_LT(sqlNow, kFallBackMinuteBeforeUs + 30 * kSecondUs);
    });
}

TEST(ScopedTestClockTest, RefusesAMalformedTime) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ScopedTestClockRefusesAMalformedTime", [&](Transaction& transaction) {
        EXPECT_THROW(ScopedTestClock(transaction, "2027-11-07 01:59"), std::invalid_argument);
        EXPECT_EQ(Util::TestClockOffsetUs(), 0);
    });
}

}  // namespace
