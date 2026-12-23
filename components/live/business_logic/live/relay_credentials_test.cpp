#include "business_logic/live/relay_credentials.h"

#include <gtest/gtest.h>

namespace Live {
namespace {

// Worked out elsewhere: the second is RFC 2202's own example, the first Python's hmac
// and the openssl command's.
TEST(RelayCredentialsTest, SignsAsTheRelayDoes) {
    EXPECT_EQ(HmacSha1Base64("north", "1433895918:guest-7"), "gns59C1gnOrI4G+4fmpg9VSChco=");
    EXPECT_EQ(HmacSha1Base64("Jefe", "what do ya want for nothing?"), "7/zfauXrL6LSdBbV8YTfnCWafHk=");
}

TEST(RelayCredentialsTest, TheNameSaysWhenItExpires) {
    // Ten minutes before the time in the example, and a part of a second.
    const RelayCredentials made =
        MakeRelayCredentials("north", "guest-7", 1433895318LL * 1000000 + 999999, 600);
    EXPECT_EQ(made.username, "1433895918:guest-7");
    EXPECT_EQ(made.credential, "gns59C1gnOrI4G+4fmpg9VSChco=");
}

TEST(RelayCredentialsTest, AnotherGuestTimeOrSecretIsAnotherPassword) {
    const RelayCredentials made = MakeRelayCredentials("north", "guest-7", 0, 600);
    EXPECT_NE(MakeRelayCredentials("north", "guest-8", 0, 600).credential, made.credential);
    EXPECT_NE(MakeRelayCredentials("north", "guest-7", 0, 601).credential, made.credential);
    EXPECT_NE(MakeRelayCredentials("south", "guest-7", 0, 600).credential, made.credential);
}

}  // namespace
}  // namespace Live
