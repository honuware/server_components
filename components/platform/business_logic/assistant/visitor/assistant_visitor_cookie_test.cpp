#include "business_logic/assistant/visitor/assistant_visitor_cookie.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "test/src/util/database_test_helper.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"

namespace Assistant {
namespace {

using ::testing::HasSubstr;
using ::testing::Not;

TEST(AssistantVisitorCookieTest, ACookieIsReadBackOnlyWhenThisSiteSignedIt) {
    const std::string visitor = NewVisitorKey();
    EXPECT_NE(visitor, NewVisitorKey());
    const std::string cookie = MakeVisitorCookie("site", visitor);

    EXPECT_EQ(ReadVisitorCookie("site", cookie), visitor);
    EXPECT_EQ(ReadVisitorCookie("another site", cookie), std::nullopt);
    // Somebody else's key with this one's signature, and other nonsense.
    EXPECT_EQ(ReadVisitorCookie(
        "site", NewVisitorKey() + cookie.substr(cookie.find('.'))), std::nullopt);
    for (const std::string& bad : { std::string(), std::string("."), visitor, visitor + ".",
             cookie + "x", "." + cookie, cookie.substr(0, cookie.size() - 1) }) {
        EXPECT_EQ(ReadVisitorCookie("site", bad), std::nullopt) << bad;
    }
    // An address's key is signed too, and is no visitor's signature.
    EXPECT_EQ(ReadVisitorCookie("site", "a." + VisitorAddressKey("site", "a")), std::nullopt);
}

TEST(AssistantVisitorCookieTest, AnAddressIsScrambledWithTheSitesKey) {
    const std::string key = VisitorAddressKey("site", "203.0.113.9");
    EXPECT_THAT(key, Not(HasSubstr("203")));
    EXPECT_EQ(key, VisitorAddressKey("site", "203.0.113.9"));
    EXPECT_NE(key, VisitorAddressKey("site", "203.0.113.10"));
    EXPECT_NE(key, VisitorAddressKey("another site", "203.0.113.9"));
}

TEST(AssistantVisitorCookieTest, AnIpv6AddressCountsAsItsNetwork) {
    const std::string key = VisitorAddressKey("site", "2001:db8:1:2:aaaa::1");
    EXPECT_EQ(key, VisitorAddressKey("site", "2001:db8:1:2:bbbb:cccc:dddd:2"));
    EXPECT_NE(key, VisitorAddressKey("site", "2001:db8:1:3:aaaa::1"));
    EXPECT_EQ(VisitorAddressKey("site", "::ffff:203.0.113.9"), VisitorAddressKey("site", "203.0.113.9"));
    EXPECT_NE(VisitorAddressKey("site", "not:an:address"), VisitorAddressKey("site", ""));
}

TEST(AssistantVisitorCookieTest, TheSitesKeyIsMadeOnceAndKept) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VisitorSigningKey", [&](Transaction& transaction) {
        const auto secrets = Secrets::Test::MakeTestSecretsHelper();
        EXPECT_EQ(secrets->LookupSecret(transaction, Secrets::kAssistantVisitorKey), "");
        const std::string key = LoadVisitorSigningKey(transaction, *secrets);
        EXPECT_GE(key.size(), 32u);
        EXPECT_EQ(LoadVisitorSigningKey(transaction, *secrets), key);
        EXPECT_NE(LoadVisitorSigningKey(transaction, *Secrets::Test::MakeTestSecretsHelper()), key);
    });
}

}  // namespace
}  // namespace Assistant
