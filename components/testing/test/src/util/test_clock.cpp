#include "test_clock.h"

#include <optional>
#include <stdexcept>
#include <string>

#include "sql_util/stored_procedures/now_us.h"
#include "util/clock.h"

namespace {

int64_t ParseOrThrow(std::string_view iso8601) {
    const std::optional<int64_t> startUs = Util::ParseIso8601Us(iso8601);
    if (!startUs.has_value()) {
        throw std::invalid_argument(
            "ScopedTestClock: not an ISO-8601 time with a zone: " + std::string(iso8601));
    }
    return *startUs;
}

}  // namespace

ScopedTestClock::ScopedTestClock(Transaction& transaction, int64_t startUs)
    : transaction_(transaction), savedOffsetUs_(Util::TestClockOffsetUs()) {
    Util::SetTestClockOffsetUs(0);
    SetOffset(startUs - Util::NowUs());
}

ScopedTestClock::ScopedTestClock(Transaction& transaction, std::string_view iso8601)
    : ScopedTestClock(transaction, ParseOrThrow(iso8601)) {
}

ScopedTestClock::~ScopedTestClock() {
    try {
        SetOffset(savedOffsetUs_);
    } catch (...) {
        // The transaction may already be aborted (a test that ended on a
        // failed statement); it is rolled back with the setting in it.
        Util::SetTestClockOffsetUs(savedOffsetUs_);
    }
}

void ScopedTestClock::SetOffset(int64_t offsetUs) {
    Util::SetTestClockOffsetUs(offsetUs);
    transaction_.RunSqlStatementReturningOneValue(
        "SELECT set_config($1, $2, true)",
        std::string(StoredProcedures::kClockOffsetSetting), std::to_string(offsetUs));
}
