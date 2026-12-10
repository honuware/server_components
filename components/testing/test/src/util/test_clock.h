#pragma once

#include <cstdint>
#include <string_view>

#include "sql_util/database_access/transaction.h"

// 6b.2 of the agentic plan: stands a test at a moment in time. For the test
// transaction and the scope's life, both clocks start at `startUs` and run
// forward in real time:
//   - C++'s Util::NowUs() (util/clock.h), and
//   - SQL's now_us(), through the honuware.clock_offset_us setting, set LOCAL
//     to the test's transaction.
// The same thing HONUWARE_TEST_CLOCK does for a whole program, so a "clock
// edges" test (a ClockEdge* gtest) sees what a server started at that moment
// would. The destructor puts both back on the wall clock.
class ScopedTestClock {
public:
    ScopedTestClock(Transaction& transaction, int64_t startUs);
    // An ISO-8601 time, as HONUWARE_TEST_CLOCK takes it. Throws
    // std::invalid_argument for anything Util::ParseIso8601Us refuses.
    ScopedTestClock(Transaction& transaction, std::string_view iso8601);
    ScopedTestClock(const ScopedTestClock&) = delete;
    ScopedTestClock& operator=(const ScopedTestClock&) = delete;
    ~ScopedTestClock();

private:
    void SetOffset(int64_t offsetUs);

    Transaction& transaction_;
    int64_t savedOffsetUs_ = 0;
};
