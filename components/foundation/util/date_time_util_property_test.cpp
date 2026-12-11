// Property-based tests (RapidCheck) for stepping dates and times across
// daylight-saving changes. Each property draws a date anywhere from 2000 to
// 2037 in a zone with DST and one without, so the spring-forward and
// fall-back days come up on every run rather than only when a hand-picked
// example happens to sit on one.

#include "date_time_util.h"

#include <cstdint>
#include <string>

#include <gtest/gtest.h>
#include <rapidcheck/gtest.h>

#include "date/date.h"

namespace {

constexpr int64_t kMinuteUs = 60LL * 1000000LL;
constexpr int64_t kHourUs = 60LL * kMinuteUs;
constexpr int64_t kDayUs = 24LL * kHourUs;

// Zones the server maps to a POSIX rule on every platform (date_time_util.cpp
// IanaToPosixTz). A name outside that list falls through to the platform,
// which Windows can't resolve, so a property over one would test the platform.
rc::Gen<std::string> GenZone() {
    return rc::gen::element<std::string>(
        "America/Los_Angeles", "America/Denver", "America/Chicago",
        "America/New_York", "America/Anchorage", "America/Phoenix",
        "Pacific/Honolulu", "UTC");
}

// A date token: UTC midnight of a calendar date, 2000-01-01 to 2037-12-31.
rc::Gen<int64_t> GenDateToken() {
    const int64_t first =
        date::sys_days{ date::year{ 2000 } / date::January / 1 }.time_since_epoch().count();
    const int64_t last =
        date::sys_days{ date::year{ 2037 } / date::December / 31 }.time_since_epoch().count();
    return rc::gen::map(rc::gen::inRange<int64_t>(first, last + 1),
        [](int64_t days) { return days * kDayUs; });
}

// The Sunday-based weekday (0 = Sunday) of a date token's calendar date.
int WeekdayOfToken(int64_t tokenUs) {
    const date::sys_days days{ date::days{ tokenUs / kDayUs } };
    return static_cast<int>(date::weekday{ days }.c_encoding());
}

}  // namespace

namespace DateTimeUtil {

// A wall-clock time on a date lands on that date in the zone, at any minute,
// including the hour a spring-forward day skips.
RC_GTEST_PROP(DateTimeUtilPropertyTest, WallClockOnADateStaysOnThatDate, ()) {
    const std::string zone = *GenZone();
    const int64_t token = *GenDateToken();
    const int minutes = *rc::gen::inRange(0, 24 * 60);
    const int64_t instant = CalendarDateWallClockToUs(token, minutes, zone);
    RC_ASSERT(LocalDateTokenUs(instant, zone) == token);
    RC_ASSERT(GetDayOfWeek(instant, zone) == WeekdayOfToken(token));
}

// From one local midnight to the next is 23, 24 or 25 hours, never anything
// else: the day a clock changes is an hour short or long, every other day is
// 24 hours. Stepping by a fixed 24 hours instead is the DST bug.
RC_GTEST_PROP(DateTimeUtilPropertyTest, NextLocalMidnightIsTwentyThreeToTwentyFiveHoursOn, ()) {
    const std::string zone = *GenZone();
    const int64_t token = *GenDateToken();
    const int64_t midnight = CalendarDateWallClockToUs(token, 0, zone);
    const int64_t nextMidnight = CalendarDateWallClockToUs(token + kDayUs, 0, zone);
    const int64_t length = nextMidnight - midnight;
    RC_ASSERT(length == 23 * kHourUs || length == 24 * kHourUs || length == 25 * kHourUs);
    if (zone == "UTC" || zone == "America/Phoenix" || zone == "Pacific/Honolulu") {
        RC_ASSERT(length == kDayUs);
    }
}

// GetMidnightUs gives the start of the instant's own local day: not after the
// instant, less than a (long) day before it, on the same local date, and a
// midnight asked for its midnight is itself.
RC_GTEST_PROP(DateTimeUtilPropertyTest, MidnightIsTheStartOfTheSameLocalDay, ()) {
    const std::string zone = *GenZone();
    const int64_t token = *GenDateToken();
    // Whole seconds: the functions work in seconds and drop the rest.
    const int64_t instant =
        CalendarDateWallClockToUs(token, 0, zone) + *rc::gen::inRange<int64_t>(0, 23 * 3600) * 1000000LL;
    const int64_t midnight = GetMidnightUs(instant, zone);
    RC_ASSERT(midnight <= instant);
    RC_ASSERT(instant - midnight < 25 * kHourUs);
    RC_ASSERT(LocalDateTokenUs(midnight, zone) == LocalDateTokenUs(instant, zone));
    RC_ASSERT(GetMidnightUs(midnight, zone) == midnight);
    RC_ASSERT(midnight == CalendarDateWallClockToUs(LocalDateTokenUs(instant, zone), 0, zone));
}

// Moving an instant to another wall-clock time keeps it on its local date,
// and it agrees with building that time from the date token directly.
RC_GTEST_PROP(DateTimeUtilPropertyTest, LocalWallClockKeepsTheLocalDate, ()) {
    const std::string zone = *GenZone();
    const int64_t token = *GenDateToken();
    const int64_t instant =
        CalendarDateWallClockToUs(token, *rc::gen::inRange(0, 24 * 60), zone);
    const int minutes = *rc::gen::inRange(0, 24 * 60);
    const int64_t moved = LocalWallClockToUs(instant, minutes, zone);
    RC_ASSERT(LocalDateTokenUs(moved, zone) == token);
    RC_ASSERT(moved == CalendarDateWallClockToUs(token, minutes, zone));
}

}  // namespace DateTimeUtil
