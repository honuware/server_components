#include "business_logic/console/authenticator_code.h"

#include <string>
#include <utility>

#include <gtest/gtest.h>

namespace Console {
namespace {

constexpr std::string_view kRfcKey = "12345678901234567890";

TEST(OperatorAuthenticatorCodeTest, GivesTheTestValuesOfRfc6238) {
    for (const auto& [seconds, code] : {
             std::pair<int64_t, const char*>{59, "94287082"},
             {1111111109, "07081804"},
             {1111111111, "14050471"},
             {1234567890, "89005924"},
             {2000000000, "69279037"},
             {20000000000, "65353130"}}) {
        const int64_t step = StepAt(seconds * 1'000'000);
        EXPECT_EQ(AuthenticatorCode(kRfcKey, step, 8), code) << seconds;
        EXPECT_EQ(AuthenticatorCode(kRfcKey, step), std::string(code).substr(2)) << seconds;
    }
}

TEST(OperatorAuthenticatorCodeTest, AStepIsThirtySeconds) {
    EXPECT_EQ(StepAt(0), 0);
    EXPECT_EQ(StepAt(29'999'999), 0);
    EXPECT_EQ(StepAt(30'000'000), 1);
}

TEST(OperatorAuthenticatorCodeTest, TakesTheStepEitherSideAndNoneAlreadyUsed) {
    const int64_t now = 50'000;
    for (int64_t step : {now - 1, now, now + 1}) {
        EXPECT_EQ(MatchingStep(kRfcKey, AuthenticatorCode(kRfcKey, step), now, 0), step);
    }
    for (int64_t step : {now - 2, now + 2}) {
        EXPECT_FALSE(MatchingStep(kRfcKey, AuthenticatorCode(kRfcKey, step), now, 0));
    }
    const std::string code = AuthenticatorCode(kRfcKey, now);
    EXPECT_FALSE(MatchingStep(kRfcKey, code, now, now));
    EXPECT_FALSE(MatchingStep(kRfcKey, code, now, now + 1));
    EXPECT_TRUE(MatchingStep(kRfcKey, code, now, now - 1));
    EXPECT_FALSE(MatchingStep(kRfcKey, "", now, 0));
    EXPECT_FALSE(MatchingStep(kRfcKey, code + "0", now, 0));
}

TEST(OperatorAuthenticatorCodeTest, Base32IsRfc4648sAndComesBack) {
    // RFC 4648 section 10, without the padding.
    for (const auto& [bytes, text] : {std::pair<const char*, const char*>{"", ""}, {"f", "MY"},
             {"fo", "MZXQ"}, {"foo", "MZXW6"}, {"foob", "MZXW6YQ"}, {"fooba", "MZXW6YTB"},
             {"foobar", "MZXW6YTBOI"}}) {
        EXPECT_EQ(Base32(bytes), text);
        EXPECT_EQ(FromBase32(text), bytes);
    }
    EXPECT_FALSE(FromBase32("MZXW1"));
    EXPECT_FALSE(FromBase32("mzxw6 !"));
}

TEST(OperatorAuthenticatorCodeTest, TheAddressEscapesTheNames) {
    const std::string address = AuthenticatorAddress("MZXW6", "a+b@example.com", "My Studio");
    EXPECT_EQ(address.rfind("otpauth://totp/", 0), 0u) << address;
    EXPECT_NE(address.find("secret=MZXW6"), std::string::npos) << address;
    EXPECT_NE(address.find("My%20Studio"), std::string::npos) << address;
    EXPECT_EQ(address.find(' '), std::string::npos) << address;
    EXPECT_EQ(address.find('+'), std::string::npos) << address;
}

}  // namespace
}  // namespace Console
