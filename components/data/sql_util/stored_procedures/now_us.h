#pragma once

#include <string_view>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace StoredProcedures {

// The PostgreSQL setting now_us() adds to the wall clock: the test clock's
// offset in microseconds (util/clock.h). DatabaseHelperInit passes it to every
// connection when a test clock runs; ScopedTestClock (honuware testing) sets it
// for one test transaction.
inline constexpr std::string_view kClockOffsetSetting = "honuware.clock_offset_us";

void CreateNowUs(Transaction& transaction);
std::string GenerateNowUsSql();

} // namespace StoredProcedures
