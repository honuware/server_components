#include "paypal_client_cache.h"

#include <gtest/gtest.h>

#include "util/http/http_client_test_util.h"

namespace PayPal {
namespace {

using Payments::Mode;

TEST(PayPalClientCacheTest, TheSameStudioModeAndKeysGetTheSameClient) {
    ClientCache cache;
    auto http = Http::Test::MakeTestHttpClient();
    auto first = cache.Get("studio-a", Mode::Live, "ID", "SECRET", http);
    ASSERT_NE(first, nullptr);
    EXPECT_EQ(cache.Get("studio-a", Mode::Live, "ID", "SECRET", http), first);
}

TEST(PayPalClientCacheTest, EachStudioAndEachModeHasItsOwnClient) {
    ClientCache cache;
    auto http = Http::Test::MakeTestHttpClient();
    auto live = cache.Get("studio-a", Mode::Live, "ID", "SECRET", http);
    auto test = cache.Get("studio-a", Mode::Test, "ID", "SECRET", http);
    auto other = cache.Get("studio-b", Mode::Live, "ID", "SECRET", http);
    EXPECT_NE(live, test);
    EXPECT_NE(live, other);
    // Making the others did not replace the first.
    EXPECT_EQ(cache.Get("studio-a", Mode::Live, "ID", "SECRET", http), live);
}

TEST(PayPalClientCacheTest, ChangedKeysGetANewClientWhichIsThenKept) {
    ClientCache cache;
    auto http = Http::Test::MakeTestHttpClient();
    auto original = cache.Get("studio-a", Mode::Live, "ID", "SECRET", http);
    auto newSecret = cache.Get("studio-a", Mode::Live, "ID", "SECRET2", http);
    EXPECT_NE(newSecret, original);
    auto newId = cache.Get("studio-a", Mode::Live, "ID2", "SECRET2", http);
    EXPECT_NE(newId, newSecret);
    EXPECT_EQ(cache.Get("studio-a", Mode::Live, "ID2", "SECRET2", http), newId);
}

TEST(PayPalClientCacheTest, WithNoHttpClientItMakesOne) {
    ClientCache cache;
    EXPECT_NE(cache.Get("studio-a", Mode::Test, "ID", "SECRET", nullptr), nullptr);
}

}  // namespace
}  // namespace PayPal
