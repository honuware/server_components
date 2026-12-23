#include "util/clock.h"

#include <chrono>
#include <cstdlib>
#include <stdexcept>
#include <string>

#include <gtest/gtest.h>

namespace Util {
namespace {

// Cross-platform setenv/unsetenv, as in bind_address_test.cpp. Windows'
// _putenv_s(name, "") removes the variable, so no test here depends on a
// variable that is set but empty.
void SetEnv(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, /*overwrite=*/1);
#endif
}

void UnsetEnv(const char* name) {
#ifdef _WIN32
    _putenv_s(name, "");
#else
    unsetenv(name);
#endif
}

// Clears the variable and the offset, and puts both back afterwards.
struct TestClockScope {
    TestClockScope() {
        const char* value = std::getenv(kTestClockEnvVar);
        hadValue = value != nullptr;
        if (hadValue) saved = value;
        savedOffsetUs = TestClockOffsetUs();
        UnsetEnv(kTestClockEnvVar);
        SetTestClockOffsetUs(0);
    }
    ~TestClockScope() {
        if (hadValue) {
            SetEnv(kTestClockEnvVar, saved.c_str());
        } else {
            UnsetEnv(kTestClockEnvVar);
        }
        SetTestClockOffsetUs(savedOffsetUs);
    }
    bool hadValue = false;
    std::string saved;
    int64_t savedOffsetUs = 0;
};

int64_t SystemNowUs() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

constexpr int64_t kSecondUs = 1000000;
// 2027-03-14T09:59:00Z, a minute before Pacific time springs forward.
constexpr int64_t kSpringForwardMinuteBeforeUs = 1805018340LL * kSecondUs;

TEST(ClockTest, UnsetRunsOnTheSystemClock) {
    TestClockScope scope;

    EXPECT_FALSE(StartClockFromEnvironment());

    EXPECT_EQ(TestClockOffsetUs(), 0);
    const int64_t before = SystemNowUs();
    const int64_t now = NowUs();
    EXPECT_GE(now, before);
    EXPECT_LT(now - before, 5 * kSecondUs);
}

TEST(ClockTest, SetStartsThereAndRunsForward) {
    TestClockScope scope;
    SetEnv(kTestClockEnvVar, "2027-03-14T09:59:00Z");

    EXPECT_TRUE(StartClockFromEnvironment());

    const int64_t first = NowUs();
    EXPECT_GE(first, kSpringForwardMinuteBeforeUs);
    EXPECT_LT(first, kSpringForwardMinuteBeforeUs + 5 * kSecondUs);
    // Runs forward, never back.
    const int64_t second = NowUs();
    EXPECT_GE(second, first);
}

TEST(ClockTest, SetWithAZoneOffsetIsTheSameInstant) {
    TestClockScope scope;
    SetEnv(kTestClockEnvVar, "2027-03-14T01:59:00-08:00");

    EXPECT_TRUE(StartClockFromEnvironment());

    const int64_t now = NowUs();
    EXPECT_GE(now, kSpringForwardMinuteBeforeUs);
    EXPECT_LT(now, kSpringForwardMinuteBeforeUs + 5 * kSecondUs);
}

TEST(ClockTest, MalformedIsRefusedWithTheValueInTheMessage) {
    TestClockScope scope;
    SetEnv(kTestClockEnvVar, "next tuesday");
    try {
        StartClockFromEnvironment();
        FAIL() << "expected a refusal";
    } catch (const std::runtime_error& error) {
        const std::string message = error.what();
        EXPECT_NE(message.find("HONUWARE_TEST_CLOCK"), std::string::npos) << message;
        EXPECT_NE(message.find("'next tuesday'"), std::string::npos) << message;
    }
    EXPECT_EQ(TestClockOffsetUs(), 0);
}

TEST(ClockTest, MalformedValuesAreRefused) {
    TestClockScope scope;
    for (const char* value : {"2027-03-14", "2027-03-14T09:59:00", "2027-03-14 09:59:00Z",
                              "2027-02-29T12:00:00Z", "2027-13-01T00:00:00Z",
                              "2027-03-14T24:00:00Z", "2027-03-14T09:60:00Z",
                              "2027-03-14T09:59:00.Z", "2027-03-14T09:59:00.1234567Z",
                              "2027-03-14T09:59:00+0800", "2027-03-14T09:59:00Zjunk",
                              " 2027-03-14T09:59:00Z"}) {
        SetEnv(kTestClockEnvVar, value);
        EXPECT_THROW(StartClockFromEnvironment(), std::runtime_error) << value;
    }
}

TEST(ClockTest, ParseIso8601UsReadsEachForm) {
    EXPECT_EQ(ParseIso8601Us("1970-01-01T00:00:00Z"), 0);
    EXPECT_EQ(ParseIso8601Us("2027-03-14T09:59:00Z"), kSpringForwardMinuteBeforeUs);
    EXPECT_EQ(ParseIso8601Us("2027-03-14T01:59:00-08:00"), kSpringForwardMinuteBeforeUs);
    EXPECT_EQ(ParseIso8601Us("2027-03-14T10:59:00+01:00"), kSpringForwardMinuteBeforeUs);
    EXPECT_EQ(ParseIso8601Us("2027-03-14T09:59:00.5Z"), kSpringForwardMinuteBeforeUs + 500000);
    EXPECT_EQ(ParseIso8601Us("2027-03-14T09:59:00.000001Z"), kSpringForwardMinuteBeforeUs + 1);
    // 29 February exists in a leap year only.
    EXPECT_EQ(ParseIso8601Us("2028-02-29T00:00:00Z"), 1835395200LL * kSecondUs);
    EXPECT_EQ(ParseIso8601Us("2027-02-29T00:00:00Z"), std::nullopt);
}

TEST(ClockTest, ProductionModeRefusesASetClock) {
    TestClockScope scope;
    SetEnv(kTestClockEnvVar, "2027-03-14T09:59:00Z");
    try {
        RefuseTestClockInProduction(true);
        FAIL() << "expected a refusal";
    } catch (const std::runtime_error& error) {
        const std::string message = error.what();
        EXPECT_NE(message.find("HONUWARE_TEST_CLOCK"), std::string::npos) << message;
        EXPECT_NE(message.find("production"), std::string::npos) << message;
    }
}

TEST(ClockTest, ProductionModeRefusesEvenAMalformedClock) {
    TestClockScope scope;
    SetEnv(kTestClockEnvVar, "garbage");
    EXPECT_THROW(RefuseTestClockInProduction(true), std::runtime_error);
}

TEST(ClockTest, ProductionModeWithNoClockStarts) {
    TestClockScope scope;
    EXPECT_NO_THROW(RefuseTestClockInProduction(true));
}

TEST(ClockTest, DevelopmentModeHonoursASetClock) {
    TestClockScope scope;
    SetEnv(kTestClockEnvVar, "2027-03-14T09:59:00Z");
    EXPECT_NO_THROW(RefuseTestClockInProduction(false));
}

TEST(ClockTest, SetTestClockOffsetUsMovesNowAndZeroStopsIt) {
    TestClockScope scope;
    SetTestClockOffsetUs(-3600LL * kSecondUs);
    const int64_t moved = NowUs();
    const int64_t system = SystemNowUs();
    EXPECT_LT(moved, system - 3590LL * kSecondUs);
    EXPECT_EQ(TestClockOffsetUs(), -3600LL * kSecondUs);

    SetTestClockOffsetUs(0);
    EXPECT_GE(NowUs(), system);
}

TEST(ClockTest, SystemClockUsIgnoresTheTestClock) {
    TestClockScope scope;
    SetTestClockOffsetUs(90LL * 86400 * kSecondUs);
    const int64_t before = SystemNowUs();
    const int64_t read = SystemClockUs();
    EXPECT_GE(read, before);
    EXPECT_LE(read, SystemNowUs());
}

}  // namespace
}  // namespace Util
