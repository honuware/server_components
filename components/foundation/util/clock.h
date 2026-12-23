#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

namespace Util {

// The server's clock (Better using Claude for Agentic development, 6b.2).
//
// Every "what time is it now" a business decision makes goes through one of two
// readers that always agree:
//   - in C++, NowUs() below;
//   - in SQL, the now_us() function (sql_util/stored_procedures/now_us.h), which
//     adds the same offset, passed to each connection as the
//     honuware.clock_offset_us setting.
// Durations and rate limits (steady_clock) and log-line timestamps stay on the
// real clock: they measure the machine, not the studio's calendar.
//
// HONUWARE_TEST_CLOCK: an ISO-8601 time with a zone, such as
// "2027-03-14T09:59:00Z" or "2027-03-14T01:59:00-08:00". When it's set the
// clock starts there when the program starts and runs forward in real time, so
// a walkthrough renders the same dates on every run and a night check can stand
// at a daylight-saving change, a month end or 29 February.
//
// Only outside production mode: Auth::ServerConfig::ValidateProdEnvironment
// calls RefuseTestClockInProduction, so a production server with the variable
// set stops at startup, as a bad HONUWARE_BIND_ADDRESS does.
constexpr const char* kTestClockEnvVar = "HONUWARE_TEST_CLOCK";

// Microseconds since the Unix epoch: the system clock, moved by the test
// clock's offset when one is running.
int64_t NowUs();

// Microseconds since the Unix epoch on the machine's own clock, never moved by
// the test clock. Only for talking to a service that checks the time against
// its own: AWS refuses a request signed minutes away from now, and gives
// credentials that expire in real time. Everything the studio decides uses
// NowUs().
int64_t SystemClockUs();

// How far the test clock is from the system clock, in microseconds. 0 when no
// test clock runs.
int64_t TestClockOffsetUs();

// Reads HONUWARE_TEST_CLOCK once, at program start, before the first database
// connection (each connection carries the offset).
//   Unset or empty: no test clock; returns false.
//   An ISO-8601 time: the clock starts there; returns true.
//   Anything else: throws std::runtime_error naming the variable and the
//   value, so a typo stops the program at startup.
bool StartClockFromEnvironment();

// Throws std::runtime_error naming HONUWARE_TEST_CLOCK when productionMode is
// true and the variable is set (to anything, even a malformed value).
void RefuseTestClockInProduction(bool productionMode);

// "YYYY-MM-DDTHH:MM:SS", an optional fraction of up to 6 digits, then "Z" or
// "+HH:MM" / "-HH:MM". Microseconds since the Unix epoch, or std::nullopt for
// anything else (no zone, an impossible date such as 2027-02-29, a space for
// the "T").
std::optional<int64_t> ParseIso8601Us(std::string_view value);

// For tests: sets the offset directly; 0 stops the test clock. A test that
// also needs SQL's now_us() to move uses ScopedTestClock (honuware testing),
// which sets both.
void SetTestClockOffsetUs(int64_t offsetUs);

}  // namespace Util
