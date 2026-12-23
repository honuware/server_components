#include "util/clock.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <stdexcept>
#include <string>

#include "date/date.h"

namespace Util {

namespace {

std::atomic<int64_t> g_testClockOffsetUs{0};

bool IsDigit(char c) {
    return c >= '0' && c <= '9';
}

// Reads `count` digits at `position`; false if any isn't a digit.
bool ReadNumber(std::string_view value, size_t position, size_t count, int& out) {
    if (position + count > value.size()) {
        return false;
    }
    int number = 0;
    for (size_t i = position; i < position + count; ++i) {
        if (!IsDigit(value[i])) {
            return false;
        }
        number = number * 10 + (value[i] - '0');
    }
    out = number;
    return true;
}

bool Expect(std::string_view value, size_t position, char c) {
    return position < value.size() && value[position] == c;
}

const char* TestClockValue() {
    const char* value = std::getenv(kTestClockEnvVar);
    if (value == nullptr || value[0] == '\0') {
        return nullptr;
    }
    return value;
}

}  // namespace

int64_t SystemClockUs() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

int64_t NowUs() {
    return SystemClockUs() + g_testClockOffsetUs.load();
}

int64_t TestClockOffsetUs() {
    return g_testClockOffsetUs.load();
}

void SetTestClockOffsetUs(int64_t offsetUs) {
    g_testClockOffsetUs.store(offsetUs);
}

std::optional<int64_t> ParseIso8601Us(std::string_view value) {
    // 0123456789012345678
    // YYYY-MM-DDTHH:MM:SS
    int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    if (!ReadNumber(value, 0, 4, year) || !Expect(value, 4, '-')
        || !ReadNumber(value, 5, 2, month) || !Expect(value, 7, '-')
        || !ReadNumber(value, 8, 2, day) || !Expect(value, 10, 'T')
        || !ReadNumber(value, 11, 2, hour) || !Expect(value, 13, ':')
        || !ReadNumber(value, 14, 2, minute) || !Expect(value, 16, ':')
        || !ReadNumber(value, 17, 2, second)) {
        return std::nullopt;
    }
    if (hour > 23 || minute > 59 || second > 59) {
        return std::nullopt;
    }
    const date::year_month_day date{
        date::year{year}, date::month{static_cast<unsigned>(month)},
        date::day{static_cast<unsigned>(day)}};
    if (!date.ok()) {
        return std::nullopt;
    }

    size_t position = 19;
    int64_t fractionUs = 0;
    if (Expect(value, position, '.')) {
        ++position;
        size_t digits = 0;
        int64_t scale = 100000;
        while (position < value.size() && IsDigit(value[position])) {
            if (digits == 6) {
                return std::nullopt;
            }
            fractionUs += (value[position] - '0') * scale;
            scale /= 10;
            ++digits;
            ++position;
        }
        if (digits == 0) {
            return std::nullopt;
        }
    }

    int64_t zoneOffsetMinutes = 0;
    if (Expect(value, position, 'Z')) {
        ++position;
    } else if (Expect(value, position, '+') || Expect(value, position, '-')) {
        const int sign = value[position] == '-' ? -1 : 1;
        int zoneHours = 0, zoneMinutes = 0;
        if (!ReadNumber(value, position + 1, 2, zoneHours) || !Expect(value, position + 3, ':')
            || !ReadNumber(value, position + 4, 2, zoneMinutes)
            || zoneHours > 23 || zoneMinutes > 59) {
            return std::nullopt;
        }
        zoneOffsetMinutes = sign * (zoneHours * 60 + zoneMinutes);
        position += 6;
    } else {
        return std::nullopt;
    }
    if (position != value.size()) {
        return std::nullopt;
    }

    const int64_t daysSinceEpoch = date::sys_days(date).time_since_epoch().count();
    const int64_t secondsSinceEpoch = daysSinceEpoch * 86400
        + hour * 3600 + minute * 60 + second - zoneOffsetMinutes * 60;
    return secondsSinceEpoch * 1000000 + fractionUs;
}

bool StartClockFromEnvironment() {
    const char* value = TestClockValue();
    if (value == nullptr) {
        g_testClockOffsetUs.store(0);
        return false;
    }
    const std::optional<int64_t> startUs = ParseIso8601Us(value);
    if (!startUs.has_value()) {
        throw std::runtime_error(
            std::string(kTestClockEnvVar) + " must be an ISO-8601 time with a zone, "
            "such as 2027-03-14T09:59:00Z or 2027-03-14T01:59:00-08:00, not '"
            + value + "'");
    }
    g_testClockOffsetUs.store(*startUs - SystemClockUs());
    return true;
}

void RefuseTestClockInProduction(bool productionMode) {
    const char* value = TestClockValue();
    if (!productionMode || value == nullptr) {
        return;
    }
    throw std::runtime_error(
        std::string(kTestClockEnvVar) + " is set ('" + value + "') but this server "
        "is in production mode. The test clock moves every date the server "
        "decides by; unset it and restart.");
}

}  // namespace Util
