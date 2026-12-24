#include "business_logic/video/video_library_service.h"

#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "sql_util/table_helpers/video_categories.h"
#include "sql_util/table_helpers/video_table_test_support.h"
#include "sql_util/table_helpers/video_tags.h"
#include "test/src/util/database_test_helper.h"

namespace Video {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using Outcome = LibraryChange::Outcome;
using namespace VideoTest;

std::vector<std::string> Values(const KeyValueTableArray& rows, const std::string& column) {
    std::vector<std::string> values;
    for (const KeyValueTable& row : rows) {
        values.push_back(row.at(column));
    }
    return values;
}

TEST(VideoLibraryServiceTest, ACategoryNeedsANameOfItsOwn) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LibraryServiceCategory", [&](Transaction& transaction) {
        VideoLibraryService service(testDb.GetDatabaseHelper());
        TableHelpers::VideoCategories categories(testDb.GetDatabaseHelper());

        const LibraryChange rope = service.SaveCategory(transaction, std::nullopt, "  Rope ");
        ASSERT_EQ(rope.outcome, Outcome::Done);
        EXPECT_EQ(categories.GetCategory(transaction, rope.id).at("name"), "Rope");
        const LibraryChange fabric = service.SaveCategory(transaction, std::nullopt, "Fabric");

        // Whatever its capitals.
        LibraryChange change = service.SaveCategory(transaction, std::nullopt, "ROPE");
        EXPECT_EQ(change.outcome, Outcome::Invalid);
        EXPECT_EQ(change.field, "name");
        EXPECT_EQ(service.SaveCategory(transaction, fabric.id, "rope").outcome, Outcome::Invalid);
        // Its own name, in other capitals, is a rename.
        EXPECT_EQ(service.SaveCategory(transaction, rope.id, "ROPE").outcome, Outcome::Done);
        EXPECT_EQ(categories.GetCategory(transaction, rope.id).at("name"), "ROPE");

        EXPECT_EQ(service.SaveCategory(transaction, std::nullopt, "   ").outcome, Outcome::Invalid);
        EXPECT_EQ(service.SaveCategory(transaction, std::nullopt, std::string(51, 'a')).outcome,
            Outcome::Invalid);
        EXPECT_EQ(service.SaveCategory(transaction, std::nullopt, "Two\nlines").outcome,
            Outcome::Invalid);
        EXPECT_EQ(service.SaveCategory(transaction, rope.id + 1000, "Nothing").outcome,
            Outcome::NotFound);
        EXPECT_EQ(categories.ListAll(transaction).size(), 2u);
    });
}

TEST(VideoLibraryServiceTest, TheCategoriesOrderIsSavedWhole) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LibraryServiceReorder", [&](Transaction& transaction) {
        VideoLibraryService service(testDb.GetDatabaseHelper());
        TableHelpers::VideoCategories categories(testDb.GetDatabaseHelper());
        const int64_t rope = AddCategory(transaction, testDb, "Rope");
        const int64_t fabric = AddCategory(transaction, testDb, "Fabric");
        const int64_t hoop = AddCategory(transaction, testDb, "Hoop");

        EXPECT_EQ(service.ReorderCategories(transaction, { hoop, rope, fabric }).outcome, Outcome::Done);
        EXPECT_THAT(Values(categories.ListAll(transaction), "name"),
            ElementsAre("Hoop", "Rope", "Fabric"));
        // One missing, one twice, one that isn't a category: nothing changes.
        for (const std::vector<int64_t>& ids : std::vector<std::vector<int64_t>>{
                 { rope, fabric }, { rope, rope, fabric }, { rope, fabric, hoop + 1000 }, {} }) {
            EXPECT_EQ(service.ReorderCategories(transaction, ids).outcome, Outcome::Conflict);
        }
        EXPECT_THAT(Values(categories.ListAll(transaction), "name"),
            ElementsAre("Hoop", "Rope", "Fabric"));
    });
}

TEST(VideoLibraryServiceTest, ACategoryInUseStaysUntilItsVideosAreMoved) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LibraryServiceDeleteCategory", [&](Transaction& transaction) {
        VideoLibraryService service(testDb.GetDatabaseHelper());
        const int64_t rope = AddCategory(transaction, testDb, "Rope");
        const int64_t fabric = AddCategory(transaction, testDb, "Fabric");
        const int64_t owner = AddPerson(transaction, testDb, "service-category@example.com");
        // A draft holds the category too.
        const int64_t video = AddVideo(transaction, testDb, owner, "Climb", "draft", "private");
        FileVideo(transaction, testDb, video, {}, rope, {});

        const LibraryChange refused = service.DeleteCategory(transaction, rope);
        EXPECT_EQ(refused.outcome, Outcome::Conflict);
        EXPECT_THAT(refused.message, HasSubstr("1 video is in this category"));
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue("SELECT count(*) FROM videos"), "1");

        FileVideo(transaction, testDb, video, {}, fabric, {});
        EXPECT_EQ(service.DeleteCategory(transaction, rope).outcome, Outcome::Done);
        EXPECT_EQ(service.DeleteCategory(transaction, rope).outcome, Outcome::NotFound);
        // The video is where it was moved to.
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT category_id FROM videos"), std::to_string(fabric));
    });
}

TEST(VideoLibraryServiceTest, RenamingMergingAndDeletingATag) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LibraryServiceTags", [&](Transaction& transaction) {
        VideoLibraryService service(testDb.GetDatabaseHelper());
        TableHelpers::VideoTags tags(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "service-tags@example.com");
        const int64_t first = AddVideo(transaction, testDb, owner, "First");
        const int64_t second = AddVideo(transaction, testDb, owner, "Second");
        FileVideo(transaction, testDb, first, {}, 0, { "Handstand", "Handstands" });
        FileVideo(transaction, testDb, second, {}, 0, { "Handstands" });
        const int64_t stays = TagId(transaction, testDb, "Handstand");
        const int64_t goes = TagId(transaction, testDb, "Handstands");
        tags.SaveOrder(transaction, stays, { first });

        // A name another tag has: those two are merged instead.
        LibraryChange change = service.RenameTag(transaction, goes, " handstand ");
        EXPECT_EQ(change.outcome, Outcome::Invalid);
        EXPECT_THAT(change.message, HasSubstr("Merge"));
        EXPECT_EQ(service.RenameTag(transaction, goes, "").outcome, Outcome::Invalid);
        EXPECT_EQ(service.RenameTag(transaction, goes + 1000, "Other").outcome, Outcome::NotFound);
        EXPECT_EQ(service.RenameTag(transaction, goes, " Hand balance ").outcome, Outcome::Done);
        EXPECT_EQ(tags.GetTag(transaction, goes).at("name"), "Hand balance");

        EXPECT_EQ(service.MergeTags(transaction, goes, goes).outcome, Outcome::Invalid);
        EXPECT_EQ(service.MergeTags(transaction, goes, stays + 1000).outcome, Outcome::NotFound);
        change = service.MergeTags(transaction, goes, stays);
        EXPECT_EQ(change.outcome, Outcome::Done);
        EXPECT_EQ(change.id, stays);
        // The tag that stays keeps its order; the video that came over has no place.
        const KeyValueTableArray rows = tags.ListVideosOfTag(transaction, stays);
        EXPECT_THAT(Values(rows, "title"), ElementsAre("First", "Second"));
        EXPECT_THAT(Values(rows, "position"), ElementsAre("1", ""));
        EXPECT_TRUE(tags.GetTag(transaction, goes).empty());

        EXPECT_EQ(service.DeleteTag(transaction, stays).outcome, Outcome::Done);
        EXPECT_EQ(service.DeleteTag(transaction, stays).outcome, Outcome::NotFound);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue("SELECT count(*) FROM videos"), "2");
    });
}

TEST(VideoLibraryServiceTest, ATagsOrderIsSavedWholeOrNotAtAll) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LibraryServiceOrder", [&](Transaction& transaction) {
        VideoLibraryService service(testDb.GetDatabaseHelper());
        TableHelpers::VideoTags tags(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "service-order@example.com");
        const int64_t one = AddVideo(transaction, testDb, owner, "One");
        const int64_t two = AddVideo(transaction, testDb, owner, "Two");
        FileVideo(transaction, testDb, one, {}, 0, { "Progression" });
        FileVideo(transaction, testDb, two, {}, 0, { "Progression" });
        const int64_t tag = TagId(transaction, testDb, "Progression");

        EXPECT_EQ(service.SaveTagOrder(transaction, tag, { two, one }).outcome, Outcome::Done);
        EXPECT_THAT(Values(tags.ListVideosOfTag(transaction, tag), "title"), ElementsAre("Two", "One"));

        // Someone adds a video to the tag; an order read before that is refused.
        const int64_t three = AddVideo(transaction, testDb, owner, "Three");
        FileVideo(transaction, testDb, three, {}, 0, { "Progression" });
        EXPECT_EQ(service.SaveTagOrder(transaction, tag, { one, two }).outcome, Outcome::Conflict);
        EXPECT_EQ(service.SaveTagOrder(transaction, tag, { one, one, two }).outcome, Outcome::Conflict);
        EXPECT_EQ(service.SaveTagOrder(transaction, tag, {}).outcome, Outcome::Conflict);
        EXPECT_EQ(service.SaveTagOrder(transaction, tag, { one, two, three + 1000 }).outcome,
            Outcome::Conflict);
        // Nothing moved.
        EXPECT_THAT(Values(tags.ListVideosOfTag(transaction, tag), "position"),
            ElementsAre("1", "2", ""));
        EXPECT_EQ(service.SaveTagOrder(transaction, tag, { three, one, two }).outcome, Outcome::Done);
        EXPECT_THAT(Values(tags.ListVideosOfTag(transaction, tag), "title"),
            ElementsAre("Three", "One", "Two"));
        EXPECT_EQ(service.SaveTagOrder(transaction, tag + 1000, {}).outcome, Outcome::NotFound);

        EXPECT_EQ(service.ClearTagOrder(transaction, tag).outcome, Outcome::Done);
        EXPECT_THAT(Values(tags.ListVideosOfTag(transaction, tag), "position"),
            ElementsAre("", "", ""));
        EXPECT_EQ(service.ClearTagOrder(transaction, tag + 1000).outcome, Outcome::NotFound);
    });
}

}  // namespace
}  // namespace Video
