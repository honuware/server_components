#include "business_logic/video/video_template_service.h"

#include <atomic>
#include <future>
#include <map>
#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "sql_util/database_access/pooled_transaction_provider.h"
#include "sql_util/table_helpers/site_assets.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/global_database_test_support.h"

namespace Video {
namespace {

using ::testing::ElementsAre;
using Outcome = SaveTemplateResult::Outcome;

VideoTemplate Template(
    const std::string& name, const std::string& kind, bool isDefault = false,
    const std::string& design = R"({"version":1})") {
    VideoTemplate item;
    item.name = name;
    item.kind = kind;
    item.isDefault = isDefault;
    item.design = Json::Value::FromText(design);
    return item;
}

TEST(VideoTemplateServiceTest, SavesReplacesAndDeletes) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TemplateSave", [&](Transaction& transaction) {
        VideoTemplateService service(testDb.GetDatabaseHelper());
        TableHelpers::SiteAssets assets(testDb.GetDatabaseHelper());
        assets.PutAsset(transaction, "logo.png", "png", "bytes");
        assets.PutAsset(transaction, "extra.png", "png", "bytes");

        VideoTemplate input = Template(" Calm ", "intro", true,
            R"({"version":1,"logo":{"asset":"logo.png"},"later":[1,"x"]})");
        input.assets = { "extra.png", "logo.png" };
        const SaveTemplateResult saved = service.Save(transaction, input);
        ASSERT_EQ(saved.outcome, Outcome::Saved) << saved.message;
        std::vector<VideoTemplate> all = service.List(transaction);
        ASSERT_EQ(all.size(), 1u);
        EXPECT_EQ(all[0].id, saved.id);
        EXPECT_EQ(all[0].name, "Calm");
        EXPECT_TRUE(all[0].isDefault);
        EXPECT_EQ(all[0].design, input.design);
        EXPECT_THAT(all[0].assets, ElementsAre("extra.png", "logo.png"));

        VideoTemplate changed = Template("Loud", "outro");
        changed.id = saved.id;
        EXPECT_EQ(service.Save(transaction, changed).id, saved.id);
        all = service.List(transaction);
        ASSERT_EQ(all.size(), 1u);
        EXPECT_EQ(all[0].kind, "outro");
        EXPECT_FALSE(all[0].isDefault);
        EXPECT_TRUE(all[0].assets.empty());

        changed.id = saved.id + 1000;
        EXPECT_EQ(service.Save(transaction, changed).outcome, Outcome::NotFound);
        EXPECT_TRUE(service.Delete(transaction, saved.id));
        EXPECT_FALSE(service.Delete(transaction, saved.id));
    });
}

TEST(VideoTemplateServiceTest, WhatIsWrongIsNamedAndNothingIsSaved) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TemplateBad", [&](Transaction& transaction) {
        VideoTemplateService service(testDb.GetDatabaseHelper());
        service.Save(transaction, Template("Kept", "intro", true));
        VideoTemplate badAsset = Template("A", "intro", true);
        badAsset.assets = { "\xC3" };
        const std::vector<std::pair<std::string, VideoTemplate>> bad = {
            { "name", Template(" ", "intro", true) },
            { "name", Template(std::string(101, 'a'), "intro", true) },
            { "name", Template("a\nb", "intro", true) },
            { "kind", Template("A", "poster", true) },
            { "design", Template("A", "intro", true, R"({"version":2})") },
            { "design", Template("A", "intro", true, R"({"version":1,"size":"big"})") },
            { "assets", Template("A", "intro", true, R"({"version":1,"sting":"none.mp3"})") },
            { "assets", badAsset },
        };
        for (const auto& [field, input] : bad) {
            const SaveTemplateResult result = service.Save(transaction, input);
            EXPECT_EQ(result.outcome, Outcome::Invalid) << field;
            EXPECT_EQ(result.field, field);
            EXPECT_FALSE(result.message.empty());
        }
        const std::vector<VideoTemplate> all = service.List(transaction);
        ASSERT_EQ(all.size(), 1u);
        EXPECT_TRUE(all[0].isDefault);
    });
}

TEST(VideoTemplateServiceTest, TheNewDefaultTakesTheMarkWithinItsKind) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TemplateDefault", [&](Transaction& transaction) {
        VideoTemplateService service(testDb.GetDatabaseHelper());
        const int64_t first = service.Save(transaction, Template("First", "intro", true)).id;
        const int64_t outro = service.Save(transaction, Template("Outro", "outro", true)).id;
        const int64_t second = service.Save(transaction, Template("Second", "intro", true)).id;
        const auto defaults = [&] {
            std::map<int64_t, bool> marks;
            for (const VideoTemplate& item : service.List(transaction)) {
                marks[item.id] = item.isDefault;
            }
            return marks;
        };
        EXPECT_EQ(defaults(), (std::map<int64_t, bool>{ { first, false }, { outro, true }, { second, true } }));
        // Moving a default to another kind takes that kind's mark.
        VideoTemplate moved = Template("Second", "outro", true);
        moved.id = second;
        service.Save(transaction, moved);
        EXPECT_EQ(defaults(), (std::map<int64_t, bool>{ { first, false }, { outro, false }, { second, true } }));
    });
}

// Two connections, each making its own template the default, over and over. In a
// database of its own, made fresh on each run, so that committing is safe.
TEST(VideoTemplateServiceTest, TwoSavedAtOnceLeaveOneDefault) {
    auto& support = GlobalDatabaseTestSupport::GetInstance();
    DatabaseHelper databaseHelper =
        support.EnsureNamedDatabase("test_honuware_video_templates", support.GetDatabaseInfo());
    PooledTransactionProvider pool(databaseHelper.GetDatabaseName(), /*maxConnections=*/2);
    constexpr int kRounds = 20;
    std::atomic<int> ready{ 0 };
    const auto run = [&](const std::string& name) {
        ready.fetch_add(1);
        while (ready.load() < 2) {
        }
        for (int i = 0; i < kRounds; ++i) {
            pool.RunInTransaction([&](Transaction& transaction) {
                VideoTemplateService(databaseHelper).Save(
                    transaction, Template(name + std::to_string(i), "intro", true));
            });
        }
    };
    std::future<void> a = std::async(std::launch::async, run, "a");
    std::future<void> b = std::async(std::launch::async, run, "b");
    EXPECT_NO_THROW(a.get());
    EXPECT_NO_THROW(b.get());
    pool.RunInTransaction([&](Transaction& transaction) {
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT count(*) FROM video_templates"), std::to_string(2 * kRounds));
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT count(*) FROM video_templates WHERE is_default"), "1");
    });
}

}  // namespace
}  // namespace Video
