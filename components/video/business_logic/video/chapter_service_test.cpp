#include "business_logic/video/chapter_service.h"

#include <chrono>
#include <functional>
#include <future>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "business_logic/create_video_tables.h"
#include "sql_util/database_access/pooled_transaction_provider.h"
#include "sql_util/table_helpers/video_chapters.h"
#include "sql_util/table_helpers/video_table_test_support.h"
#include "sql_util/table_helpers/videos.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/global_database_test_support.h"

namespace Video {
namespace {

using Outcome = ChapterResult::Outcome;

Chapter At(int64_t startMs, const std::string& title, std::optional<int64_t> kindId = std::nullopt) {
    Chapter chapter;
    chapter.startMs = startMs;
    chapter.title = title;
    chapter.kindId = kindId;
    return chapter;
}

ChapterKind Kind(const std::string& name, int64_t id = 0) {
    ChapterKind kind;
    kind.id = id;
    kind.name = name;
    return kind;
}

int64_t AddMinuteLongVideo(Transaction& transaction, TestDatabaseUtil& testDb) {
    const int64_t owner = VideoTest::AddPerson(transaction, testDb, "chapter-service@example.com");
    const int64_t video = VideoTest::AddVideo(transaction, testDb, owner, "One", "ready", "public");
    TableHelpers::Videos(testDb.GetDatabaseHelper())
        .UpdateVideo(transaction, video, { { "duration_ms", "60000" } });
    return video;
}

TEST(ChapterServiceTest, ReplacePutsTheNewOnesInPlaceOfTheOld) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ChapterReplace", [&](Transaction& transaction) {
        ChapterService service(testDb.GetDatabaseHelper());
        const int64_t video = AddMinuteLongVideo(transaction, testDb);
        ChapterKind demo = Kind("Show");
        demo.icon = "star";
        const int64_t kind = service.SaveKind(transaction, demo).id;

        EXPECT_EQ(service.Replace(transaction, video, { At(0, "Old"), At(10, "Older") }).outcome,
            Outcome::Saved);
        EXPECT_EQ(service.Replace(transaction, video, { At(0, " Start "), At(59999, "End", kind) }).outcome,
            Outcome::Saved);

        const std::vector<Chapter> chapters = service.List(transaction, video);
        ASSERT_EQ(chapters.size(), 2u);
        EXPECT_EQ(chapters[0].title, "Start");
        EXPECT_FALSE(chapters[0].kindId.has_value());
        EXPECT_EQ(chapters[1].startMs, 59999);
        EXPECT_EQ(chapters[1].kindId, kind);
        EXPECT_EQ(chapters[1].kindName, "Show");
        EXPECT_EQ(chapters[1].kindIcon, "star");

        EXPECT_EQ(service.Replace(transaction, video, {}).outcome, Outcome::Saved);
        EXPECT_TRUE(service.List(transaction, video).empty());
    });
}

TEST(ChapterServiceTest, ABadListChangesNothing) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ChapterBad", [&](Transaction& transaction) {
        ChapterService service(testDb.GetDatabaseHelper());
        const int64_t video = AddMinuteLongVideo(transaction, testDb);
        ASSERT_EQ(service.Replace(transaction, video, { At(0, "Kept") }).outcome, Outcome::Saved);

        const std::map<std::string, std::vector<Chapter>> bad = {
            { "out of order", { At(20, "A"), At(10, "B") } },
            { "the same start", { At(10, "A"), At(10, "B") } },
            { "before the start", { At(-1, "A") } },
            { "at the end", { At(60000, "A") } },
            { "no title", { At(0, "  ") } },
            { "a long title", { At(0, std::string(201, 'a')) } },
            { "a line break", { At(0, "a\nb") } },
            { "not UTF-8", { At(0, "\xC3") } },
            { "no such kind", { At(0, "A", 999999) } },
            { "too many", std::vector<Chapter>(ChapterService::kMaxChapters + 1, At(0, "A")) },
        };
        for (const auto& [name, chapters] : bad) {
            const ChapterResult result = service.Replace(transaction, video, chapters);
            EXPECT_EQ(result.outcome, Outcome::Invalid) << name;
            EXPECT_FALSE(result.field.empty()) << name;
            EXPECT_FALSE(result.message.empty()) << name;
        }
        ASSERT_EQ(service.List(transaction, video).size(), 1u);
        EXPECT_EQ(service.List(transaction, video)[0].title, "Kept");
        EXPECT_EQ(service.Replace(transaction, video + 1000, {}).outcome, Outcome::NotFound);
    });
}

TEST(ChapterServiceTest, WithoutALengthAnyStartWillDo) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ChapterNoLength", [&](Transaction& transaction) {
        ChapterService service(testDb.GetDatabaseHelper());
        const int64_t owner = VideoTest::AddPerson(transaction, testDb, "no-length@example.com");
        const int64_t video = VideoTest::AddVideo(transaction, testDb, owner, "One", "ready", "public");
        EXPECT_EQ(service.Replace(transaction, video, { At(7200000, "Late") }).outcome, Outcome::Saved);
    });
}

TEST(ChapterServiceTest, KindsAreSeededOnceAndCanBeChanged) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ChapterKinds", [&](Transaction& transaction) {
        ChapterService service(testDb.GetDatabaseHelper());
        PopulateChapterKinds(transaction);
        std::vector<ChapterKind> kinds = service.ListKinds(transaction);
        ASSERT_EQ(kinds.size(), 5u);
        const std::vector<std::string> names = {
            "Explanation", "Breakdown", "Demo", "Practice", "Q&A" };
        for (size_t i = 0; i < names.size(); ++i) {
            EXPECT_EQ(kinds[i].name, names[i]);
            EXPECT_FALSE(kinds[i].icon.empty());
        }
        kinds[0].name = " Theory ";
        EXPECT_EQ(service.SaveKind(transaction, kinds[0]).outcome, Outcome::Saved);
        EXPECT_EQ(service.DeleteKind(transaction, kinds[1].id).outcome, Outcome::Saved);
        // Neither comes back.
        PopulateChapterKinds(transaction);
        kinds = service.ListKinds(transaction);
        ASSERT_EQ(kinds.size(), 4u);
        EXPECT_EQ(kinds[0].name, "Theory");
        EXPECT_EQ(kinds[1].name, "Demo");
    });
}

TEST(ChapterServiceTest, AKindNeedsANameOfItsOwn) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ChapterKindNames", [&](Transaction& transaction) {
        ChapterService service(testDb.GetDatabaseHelper());
        const int64_t demo = service.SaveKind(transaction, Kind("Demo")).id;
        EXPECT_EQ(service.SaveKind(transaction, Kind("dEMO")).outcome, Outcome::Invalid);
        EXPECT_EQ(service.SaveKind(transaction, Kind("DEMO", demo)).outcome, Outcome::Saved);
        EXPECT_EQ(service.SaveKind(transaction, Kind(" ")).outcome, Outcome::Invalid);
        EXPECT_EQ(service.SaveKind(transaction, Kind(std::string(51, 'a'))).outcome, Outcome::Invalid);
        EXPECT_EQ(service.SaveKind(transaction, Kind("New", demo + 1000)).outcome, Outcome::NotFound);
        ChapterKind badIcon = Kind("Icon");
        badIcon.icon = "a\nb";
        EXPECT_EQ(service.SaveKind(transaction, badIcon).field, "icon");
    });
}

TEST(ChapterServiceTest, AKindInUseIsKept) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ChapterKindInUse", [&](Transaction& transaction) {
        ChapterService service(testDb.GetDatabaseHelper());
        const int64_t video = AddMinuteLongVideo(transaction, testDb);
        const int64_t kind = service.SaveKind(transaction, Kind("Used")).id;
        service.Replace(transaction, video, { At(0, "One", kind) });
        EXPECT_EQ(service.DeleteKind(transaction, kind).outcome, Outcome::InUse);
        EXPECT_EQ(service.List(transaction, video).size(), 1u);
        service.Replace(transaction, video, {});
        EXPECT_EQ(service.DeleteKind(transaction, kind).outcome, Outcome::Saved);
        EXPECT_EQ(service.DeleteKind(transaction, kind).outcome, Outcome::NotFound);
    });
}

// Whether `count` connections come to be waiting for a lock in the pool's database.
bool ComeToWait(PooledTransactionProvider& pool, int count) {
    for (int i = 0; i < 1000; ++i) {
        std::string waiting;
        // A new transaction each time: pg_stat_activity doesn't change within one.
        pool.RunInTransaction([&](Transaction& transaction) {
            waiting = transaction.RunSqlStatementReturningOneValue(
                "SELECT count(*) FROM pg_stat_activity "
                "WHERE datname = current_database() AND wait_event_type = 'Lock'");
        });
        if (waiting == std::to_string(count)) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

// A kind deleted and saved at the same moment. Holding the kind's row stops the delete
// partway, so that the save always starts in the middle of it. In a database of its
// own, made fresh on each run, so that committing is safe.
TEST(ChapterServiceTest, AKindDeletedWhileItIsSavedIsDeleted) {
    auto& support = GlobalDatabaseTestSupport::GetInstance();
    DatabaseHelper databaseHelper =
        support.EnsureNamedDatabase("test_honuware_chapter_kinds", support.GetDatabaseInfo());
    PooledTransactionProvider pool(databaseHelper.GetDatabaseName(), /*maxConnections=*/4);
    int64_t kind = 0;
    pool.RunInTransaction([&](Transaction& transaction) {
        kind = ChapterService(databaseHelper).SaveKind(transaction, Kind("Unused")).id;
    });
    const auto start = [&](const std::function<ChapterResult(Transaction&)>& call) {
        return std::async(std::launch::async, [&pool, call]() {
            Outcome outcome = Outcome::Invalid;
            pool.RunInTransaction([&](Transaction& transaction) { outcome = call(transaction).outcome; });
            return outcome;
        });
    };
    std::future<Outcome> deleted;
    std::future<Outcome> saved;
    pool.RunInTransaction([&](Transaction& transaction) {
        ASSERT_TRUE(TableHelpers::ChapterKinds(databaseHelper).KeepKind(transaction, kind));
        deleted = start([&](Transaction& other) {
            return ChapterService(databaseHelper).DeleteKind(other, kind);
        });
        EXPECT_TRUE(ComeToWait(pool, 1));
        saved = start([&](Transaction& other) {
            return ChapterService(databaseHelper).SaveKind(other, Kind("Renamed", kind));
        });
        EXPECT_TRUE(ComeToWait(pool, 2));
    });
    // Neither throws: a deadlock would end one of them.
    EXPECT_NO_THROW(EXPECT_EQ(deleted.get(), Outcome::Saved));
    EXPECT_NO_THROW(EXPECT_EQ(saved.get(), Outcome::NotFound));
}

}  // namespace
}  // namespace Video
