#include "util/secrets/site_settings_generation.h"

#include <thread>
#include <vector>

#include <gtest/gtest.h>

namespace Secrets {
namespace {

TEST(SiteSettingsGenerationTest, GoesUpByOneForEachChange) {
    std::uint64_t before = SiteSettingsGeneration();
    NoteSiteSettingsChanged();
    EXPECT_EQ(SiteSettingsGeneration(), before + 1);
    NoteSiteSettingsChanged();
    NoteSiteSettingsChanged();
    EXPECT_EQ(SiteSettingsGeneration(), before + 3);
}

TEST(SiteSettingsGenerationTest, CountsChangesFromManyThreads) {
    std::uint64_t before = SiteSettingsGeneration();
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([] {
            for (int i = 0; i < 1000; ++i) {
                NoteSiteSettingsChanged();
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    EXPECT_EQ(SiteSettingsGeneration(), before + 4000);
}

}  // namespace
}  // namespace Secrets
