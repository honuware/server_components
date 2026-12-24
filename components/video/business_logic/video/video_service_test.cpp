#include "business_logic/video/video_service.h"

#include <string>
#include <utility>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "db_schema/video_sources.h"
#include "sql_util/table_helpers/video_sources.h"
#include "sql_util/table_helpers/video_table_test_support.h"
#include "test/src/util/database_test_helper.h"

namespace Video {
namespace {

using Outcome = SaveVideoResult::Outcome;

VideoInput GoodInput() {
    VideoInput input;
    input.title = "Morning flow";
    input.sourceUrl = "https://youtu.be/dQw4w9WgXcQ";
    input.status = "ready";
    input.visibility = "public";
    return input;
}

int64_t CountVideos(Transaction& transaction) {
    return std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT count(*) FROM videos"));
}

TEST(VideoServiceTest, CreateSavesTheVideoItsSourceAndItsPermissions) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ServiceCreate", [&](Transaction& transaction) {
        VideoService service(testDb.GetDatabaseHelper());
        const int64_t owner = VideoTest::AddPerson(transaction, testDb, "service-create@example.com");
        const int64_t gold = VideoTest::AddPermission(transaction, testDb, "service_gold");
        const int64_t silver = VideoTest::AddPermission(transaction, testDb, "service_silver");
        VideoInput input = GoodInput();
        input.title = "  Morning flow\n";
        input.description = "Slow.\n\tThen slower.";
        input.visibility = "permission";
        input.permissionIds = { silver, gold, silver };
        input.durationMs = 0;

        const SaveVideoResult result = service.Create(transaction, input, owner);
        ASSERT_EQ(result.outcome, Outcome::Saved) << result.message;
        const auto video = service.Load(transaction, result.id);
        ASSERT_TRUE(video.has_value());
        EXPECT_EQ(video->title, "Morning flow");
        EXPECT_EQ(video->description, "Slow.\n\tThen slower.");
        EXPECT_EQ(video->ownerPersonId, owner);
        EXPECT_EQ(video->status, "ready");
        EXPECT_EQ(video->visibility, "permission");
        EXPECT_EQ(video->durationMs, 0);
        EXPECT_THAT(video->permissionIds, ::testing::UnorderedElementsAre(gold, silver));
        const VideoSourceRecord source = VideoSourceFromKeyValueTable(
            TableHelpers::VideoSources(testDb.GetDatabaseHelper()).GetPrimary(transaction, result.id));
        EXPECT_EQ(source.provider, "youtube");
        EXPECT_EQ(source.externalRef, "dQw4w9WgXcQ");
        EXPECT_FALSE(service.Load(transaction, result.id + 1000).has_value());
    });
}

TEST(VideoServiceTest, RefusesWhatIsWrongAndNamesTheField) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ServiceRefuse", [&](Transaction& transaction) {
        VideoService service(testDb.GetDatabaseHelper());
        const int64_t owner = VideoTest::AddPerson(transaction, testDb, "service-refuse@example.com");
        const int64_t gold = VideoTest::AddPermission(transaction, testDb, "service_refuse_gold");
        const SaveVideoResult saved = service.Create(transaction, GoodInput(), owner);
        ASSERT_EQ(saved.outcome, Outcome::Saved);

        auto expectRefused = [&](const std::string& field, auto change) {
            VideoInput input = GoodInput();
            input.title = "Changed";
            change(input);
            for (const SaveVideoResult& result : {
                     service.Create(transaction, input, owner),
                     service.Update(transaction, saved.id, input) }) {
                EXPECT_EQ(result.outcome, Outcome::Invalid) << field;
                EXPECT_EQ(result.field, field);
                EXPECT_NE(result.message, "") << field;
            }
            EXPECT_EQ(CountVideos(transaction), 1) << field;
            EXPECT_EQ(service.Load(transaction, saved.id)->title, "Morning flow") << field;
        };
        expectRefused("title", [](VideoInput& input) { input.title = ""; });
        expectRefused("title", [](VideoInput& input) { input.title = " \t\n "; });
        expectRefused("title", [](VideoInput& input) { input.title = std::string(201, 'a'); });
        expectRefused("title", [](VideoInput& input) { input.title = std::string("a\0b", 3); });
        expectRefused("title", [](VideoInput& input) { input.title = "two\nlines"; });
        expectRefused("description", [](VideoInput& input) { input.description = std::string(5001, 'a'); });
        expectRefused("description", [](VideoInput& input) { input.description = std::string("a\0b", 3); });
        expectRefused("source_url", [](VideoInput& input) { input.sourceUrl = ""; });
        expectRefused("source_url", [](VideoInput& input) { input.sourceUrl = "javascript:alert(1)"; });
        expectRefused("source_url", [](VideoInput& input) { input.sourceUrl = "https://evil.test/embed/dQw4w9WgXcQ"; });
        expectRefused("status", [](VideoInput& input) { input.status = "published"; });
        expectRefused("status", [](VideoInput& input) { input.status = ""; });
        expectRefused("visibility", [](VideoInput& input) { input.visibility = "everyone"; });
        expectRefused("visibility", [](VideoInput& input) { input.visibility = ""; });
        expectRefused("permission_ids", [](VideoInput& input) { input.visibility = "permission"; });
        expectRefused("permission_ids", [&](VideoInput& input) { input.permissionIds = { gold }; });
        expectRefused("permission_ids", [&](VideoInput& input) {
            input.visibility = "permission";
            input.permissionIds = { gold, gold + 1000 };
        });
        expectRefused("duration_ms", [](VideoInput& input) { input.durationMs = -1; });
    });
}

// Postgres refuses these too, but by failing the statement.
TEST(VideoServiceTest, RefusesTextThatIsNotUtf8) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ServiceNotUtf8", [&](Transaction& transaction) {
        VideoService service(testDb.GetDatabaseHelper());
        const int64_t owner = VideoTest::AddPerson(transaction, testDb, "service-not-utf8@example.com");
        const SaveVideoResult saved = service.Create(transaction, GoodInput(), owner);
        ASSERT_EQ(saved.outcome, Outcome::Saved);
        for (const std::string& bad : std::vector<std::string>{
                 "\xED\xA0\xBE\xED\xB7\x98",  // an emoji as two surrogates, each its own sequence
                 "\xED\xA0\xBD",              // half of one
                 "\xFF",
                 "\x80",                      // continues nothing
                 "\xC3",                      // cut short
                 "\xE2\x82",
                 "\xF0\x9F\xA7",
                 "\xC0\xAF",                  // longer than the character needs
                 "\xE0\x9F\xBF",
                 "\xF0\x8F\xBF\xBF",
                 "\xF4\x90\x80\x80",          // past the last character
             }) {
            // At the end, and with a letter where the next byte should be.
            for (const std::string& text : { "Yoga " + bad, "Yoga " + bad + "z" }) {
                VideoInput badTitle = GoodInput();
                badTitle.title = text;
                VideoInput badDescription = GoodInput();
                badDescription.description = text;
                for (const auto& [field, input] : std::vector<std::pair<std::string, VideoInput>>{
                         { "title", badTitle }, { "description", badDescription } }) {
                    for (const SaveVideoResult& result : {
                             service.Create(transaction, input, owner),
                             service.Update(transaction, saved.id, input) }) {
                        EXPECT_EQ(result.outcome, Outcome::Invalid) << ::testing::PrintToString(text);
                        EXPECT_EQ(result.field, field) << ::testing::PrintToString(text);
                        EXPECT_NE(result.message, "");
                    }
                }
            }
        }
        EXPECT_EQ(CountVideos(transaction), 1);
        EXPECT_EQ(service.Load(transaction, saved.id)->title, "Morning flow");
    });
}

TEST(VideoServiceTest, SavesEveryLengthOfUtf8Character) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ServiceUtf8", [&](Transaction& transaction) {
        VideoService service(testDb.GetDatabaseHelper());
        const int64_t owner = VideoTest::AddPerson(transaction, testDb, "service-utf8@example.com");
        // The first and last character of each length, those either side of the
        // surrogates, and an emoji.
        VideoInput input = GoodInput();
        input.title = "Yoga \xF0\x9F\xA7\x98";
        input.description =
            "~\xC2\x80\xDF\xBF\xE0\xA0\x80\xED\x9F\xBF\xEE\x80\x80\xEF\xBF\xBF"
            "\xF0\x90\x80\x80\xF4\x8F\xBF\xBF";
        const SaveVideoResult result = service.Create(transaction, input, owner);
        ASSERT_EQ(result.outcome, Outcome::Saved) << result.message;
        const auto video = service.Load(transaction, result.id);
        ASSERT_TRUE(video.has_value());
        EXPECT_EQ(video->title, input.title);
        EXPECT_EQ(video->description, input.description);
    });
}

TEST(VideoServiceTest, LengthsAreInCharacters) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ServiceLengths", [&](Transaction& transaction) {
        VideoService service(testDb.GetDatabaseHelper());
        const int64_t owner = VideoTest::AddPerson(transaction, testDb, "service-lengths@example.com");
        VideoInput input = GoodInput();
        input.title.clear();
        for (int i = 0; i < 200; ++i) {
            input.title += "\xC3\xA9";
        }
        input.description = std::string(5000, 'a');
        const SaveVideoResult result = service.Create(transaction, input, owner);
        ASSERT_EQ(result.outcome, Outcome::Saved) << result.message;
        EXPECT_EQ(service.Load(transaction, result.id)->title, input.title);
        input.title += "\xC3\xA9";
        EXPECT_EQ(service.Create(transaction, input, owner).field, "title");
    });
}

TEST(VideoServiceTest, UpdateReplacesEverythingButTheOwner) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ServiceUpdate", [&](Transaction& transaction) {
        VideoService service(testDb.GetDatabaseHelper());
        const int64_t owner = VideoTest::AddPerson(transaction, testDb, "service-update@example.com");
        const int64_t gold = VideoTest::AddPermission(transaction, testDb, "service_update_gold");
        VideoInput input = GoodInput();
        input.description = "Old";
        input.durationMs = 1000;
        input.visibility = "permission";
        input.permissionIds = { gold };
        const int64_t id = service.Create(transaction, input, owner).id;

        VideoInput next = GoodInput();
        next.title = "Evening flow";
        next.status = "draft";
        next.visibility = "private";
        const SaveVideoResult result = service.Update(transaction, id, next);
        ASSERT_EQ(result.outcome, Outcome::Saved) << result.message;
        EXPECT_EQ(result.id, id);
        const auto video = service.Load(transaction, id);
        EXPECT_EQ(video->title, "Evening flow");
        EXPECT_EQ(video->description, "");
        EXPECT_FALSE(video->durationMs.has_value());
        EXPECT_EQ(video->status, "draft");
        EXPECT_EQ(video->visibility, "private");
        EXPECT_EQ(video->ownerPersonId, owner);
        EXPECT_TRUE(video->permissionIds.empty());

        // Gone is gone, whatever else is wrong with the request.
        EXPECT_EQ(service.Update(transaction, id + 1000, next).outcome, Outcome::NotFound);
        EXPECT_EQ(service.Update(transaction, id + 1000, VideoInput()).outcome, Outcome::NotFound);
    });
}

// Who the app says can teach.
class TheseCanTeach : public VideoInstructorSource {
public:
    explicit TheseCanTeach(std::vector<int64_t> ids) : ids_(std::move(ids)) {}
    std::vector<int64_t> GetInstructorPersonIds(Transaction&, DatabaseHelper) const override {
        return ids_;
    }

private:
    std::vector<int64_t> ids_;
};

std::string Filing(Transaction& transaction, int64_t videoId) {
    return transaction.RunSqlStatementReturningOneValue(
        "SELECT COALESCE((SELECT string_agg(person_id::text, ',' ORDER BY sort_order) "
        "FROM video_instructors WHERE video_id = v.id), '') || '|' "
        "|| COALESCE((SELECT name::text FROM video_categories WHERE id = v.category_id), '') || '|' "
        "|| COALESCE((SELECT string_agg(t.name::text, ',' ORDER BY t.name) "
        "FROM video_tag_assignments a JOIN video_tags t ON t.id = a.tag_id "
        "WHERE a.video_id = v.id), '') FROM videos v WHERE v.id = $1::bigint",
        std::to_string(videoId));
}

// The creator app publishes through the same saves and doesn't know these
// fields: one that's left out is left alone.
TEST(VideoServiceTest, ASaveThatLeavesOutTheFilingChangesNoneOfIt) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ServiceFiling", [&](Transaction& transaction) {
        const int64_t owner = VideoTest::AddPerson(transaction, testDb, "filing-owner@example.com");
        const int64_t jenn = VideoTest::AddPerson(transaction, testDb, "filing-jenn@example.com");
        const int64_t pj = VideoTest::AddPerson(transaction, testDb, "filing-pj@example.com");
        const int64_t rope = VideoTest::AddCategory(transaction, testDb, "Rope");
        const TheseCanTeach source({ jenn, pj });
        VideoService service(testDb.GetDatabaseHelper(), &source);

        VideoInput input = GoodInput();
        input.instructorPersonIds = std::vector<int64_t>{ pj, jenn };
        input.setsCategory = true;
        input.categoryId = rope;
        input.tagNames = std::vector<std::string>{ " Handstand ", "rope", "HANDSTAND" };
        const SaveVideoResult created = service.Create(transaction, input, owner);
        ASSERT_EQ(created.outcome, Outcome::Saved) << created.message;
        const std::string filed =
            std::to_string(pj) + "," + std::to_string(jenn) + "|Rope|Handstand,rope";
        EXPECT_EQ(Filing(transaction, created.id), filed);

        // The older fields are replaced whole; these aren't touched.
        VideoInput plain = GoodInput();
        plain.title = "Renamed";
        ASSERT_EQ(service.Update(transaction, created.id, plain).outcome, Outcome::Saved);
        EXPECT_EQ(service.Load(transaction, created.id)->title, "Renamed");
        EXPECT_EQ(Filing(transaction, created.id), filed);
        EXPECT_EQ(service.Load(transaction, created.id)->categoryId, rope);
        // One named alone changes alone.
        VideoInput tagsOnly = GoodInput();
        tagsOnly.tagNames = std::vector<std::string>{ "Rope", "Silks" };
        ASSERT_EQ(service.Update(transaction, created.id, tagsOnly).outcome, Outcome::Saved);
        EXPECT_EQ(Filing(transaction, created.id),
            std::to_string(pj) + "," + std::to_string(jenn) + "|Rope|rope,Silks");
        // Named and empty clears.
        VideoInput cleared = GoodInput();
        cleared.instructorPersonIds = std::vector<int64_t>{};
        cleared.setsCategory = true;
        cleared.tagNames = std::vector<std::string>{};
        ASSERT_EQ(service.Update(transaction, created.id, cleared).outcome, Outcome::Saved);
        EXPECT_EQ(Filing(transaction, created.id), "||");
        EXPECT_FALSE(service.Load(transaction, created.id)->categoryId.has_value());

        // A video made without them has none.
        const SaveVideoResult bare = service.Create(transaction, GoodInput(), owner);
        EXPECT_EQ(Filing(transaction, bare.id), "||");
    });
}

TEST(VideoServiceTest, FilingIsCheckedAndNothingIsSavedWhenItIsWrong) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ServiceFilingRules", [&](Transaction& transaction) {
        const int64_t owner = VideoTest::AddPerson(transaction, testDb, "rules-owner@example.com");
        const int64_t jenn = VideoTest::AddPerson(transaction, testDb, "rules-jenn@example.com");
        const int64_t pj = VideoTest::AddPerson(transaction, testDb, "rules-pj@example.com");
        const TheseCanTeach source({ jenn });
        VideoService service(testDb.GetDatabaseHelper(), &source);
        const auto fieldOf = [&](const VideoInput& input) {
            const SaveVideoResult result = service.Create(transaction, input, owner);
            EXPECT_EQ(result.outcome, Outcome::Invalid);
            return result.field;
        };

        VideoInput input = GoodInput();
        input.instructorPersonIds = std::vector<int64_t>{ jenn, pj };
        EXPECT_EQ(fieldOf(input), "instructor_person_ids");
        // Twenty instructors at most, even when every one of them can teach.
        std::vector<int64_t> crowd;
        for (int i = 0; i < 21; ++i) {
            crowd.push_back(VideoTest::AddPerson(
                transaction, testDb, "rules-crowd-" + std::to_string(i) + "@example.com"));
        }
        const TheseCanTeach everyone(crowd);
        VideoService crowded(testDb.GetDatabaseHelper(), &everyone);
        input = GoodInput();
        input.instructorPersonIds = crowd;
        SaveVideoResult tooMany = crowded.Create(transaction, input, owner);
        EXPECT_EQ(tooMany.outcome, Outcome::Invalid);
        EXPECT_EQ(tooMany.field, "instructor_person_ids");
        EXPECT_EQ(tooMany.message, "A video has 20 instructors at most.");
        crowd.pop_back();
        input.instructorPersonIds = crowd;
        tooMany = crowded.Create(transaction, input, owner);
        EXPECT_EQ(tooMany.outcome, Outcome::Saved);
        ASSERT_TRUE(crowded.Delete(transaction, tooMany.id));
        input = GoodInput();
        input.tagNames = std::vector<std::string>{ "Fine", "" };
        EXPECT_EQ(service.Create(transaction, input, owner).message, "A tag needs a name.");
        input.tagNames = std::vector<std::string>(31, "Same");
        EXPECT_EQ(service.Create(transaction, input, owner).message, "A video has 30 tags at most.");

        input = GoodInput();
        input.setsCategory = true;
        input.categoryId = 999999;
        EXPECT_EQ(fieldOf(input), "category_id");
        for (const std::vector<std::string>& names : std::vector<std::vector<std::string>>{
                 { "Fine", "  " }, { std::string(51, 'a') }, { "Two\nlines\n" },
                 std::vector<std::string>(31, "Same") }) {
            input = GoodInput();
            input.tagNames = names;
            EXPECT_EQ(fieldOf(input), "tag_names") << names[0];
        }
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT (SELECT count(*) FROM videos) + (SELECT count(*) FROM video_tags)"), "0");

        // With no source, nobody can be added, and a video keeps who it has.
        input = GoodInput();
        input.instructorPersonIds = std::vector<int64_t>{ jenn };
        const int64_t id = service.Create(transaction, input, owner).id;
        VideoService withoutSource(testDb.GetDatabaseHelper());
        EXPECT_EQ(withoutSource.Update(transaction, id, input).outcome, Outcome::Saved);
        input.instructorPersonIds = std::vector<int64_t>{ jenn, pj };
        EXPECT_EQ(withoutSource.Update(transaction, id, input).field, "instructor_person_ids");
        EXPECT_EQ(Filing(transaction, id), std::to_string(jenn) + "||");
    });
}

// added_at is when the video first went on the site.
TEST(VideoServiceTest, AddedAtIsSetWhenAVideoIsFirstReadyAndNeverAgain) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ServiceAddedAt", [&](Transaction& transaction) {
        VideoService service(testDb.GetDatabaseHelper());
        const int64_t owner = VideoTest::AddPerson(transaction, testDb, "added-owner@example.com");
        VideoInput input = GoodInput();
        input.status = "draft";
        const int64_t id = service.Create(transaction, input, owner).id;
        // A draft has none.
        EXPECT_FALSE(service.Load(transaction, id)->addedAtUs.has_value());

        input.status = "ready";
        ASSERT_EQ(service.Update(transaction, id, input).outcome, Outcome::Saved);
        const std::optional<int64_t> addedAt = service.Load(transaction, id)->addedAtUs;
        ASSERT_TRUE(addedAt.has_value());
        // Taking it off and putting it back doesn't change it.
        transaction.RunSqlStatement("UPDATE videos SET added_at = added_at - 1000");
        for (const char* status : { "archived", "ready", "draft", "ready" }) {
            input.status = status;
            ASSERT_EQ(service.Update(transaction, id, input).outcome, Outcome::Saved);
            EXPECT_EQ(service.Load(transaction, id)->addedAtUs, *addedAt - 1000) << status;
        }
        // One made ready at once has it from the start.
        const int64_t ready = service.Create(transaction, GoodInput(), owner).id;
        EXPECT_TRUE(service.Load(transaction, ready)->addedAtUs.has_value());
    });
}

TEST(VideoServiceTest, ANewAddressBecomesThePrimarySource) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ServiceSource", [&](Transaction& transaction) {
        // As a real database has it: one primary per video.
        DbSchema::CreateVideoSourcesIndexes(transaction);
        VideoService service(testDb.GetDatabaseHelper());
        TableHelpers::VideoSources sources(testDb.GetDatabaseHelper());
        const int64_t owner = VideoTest::AddPerson(transaction, testDb, "service-source@example.com");
        VideoInput input = GoodInput();
        const int64_t id = service.Create(transaction, input, owner).id;
        auto save = [&](const std::string& address, const std::string& ref, size_t count) {
            input.sourceUrl = address;
            ASSERT_EQ(service.Update(transaction, id, input).outcome, Outcome::Saved);
            EXPECT_EQ(sources.GetPrimary(transaction, id).at("external_ref"), ref);
            EXPECT_EQ(sources.ListForVideo(transaction, id).size(), count);
        };
        save("https://www.youtube.com/watch?v=dQw4w9WgXcQ", "dQw4w9WgXcQ", 1);  // the same video
        save("https://cdn.example.com/a.mp4", "https://cdn.example.com/a.mp4", 2);
        EXPECT_EQ(sources.GetPrimary(transaction, id).at("mime_type"), "video/mp4");
        save("https://youtu.be/dQw4w9WgXcQ", "dQw4w9WgXcQ", 2);  // back to the first
    });
}

TEST(VideoServiceTest, DeleteTakesThePosterToo) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ServiceDelete", [&](Transaction& transaction) {
        VideoService service(testDb.GetDatabaseHelper());
        const int64_t owner = VideoTest::AddPerson(transaction, testDb, "service-delete@example.com");
        const int64_t gone = service.Create(transaction, GoodInput(), owner).id;
        const int64_t kept = service.Create(transaction, GoodInput(), owner).id;
        for (int64_t id : { gone, kept }) {
            VideoTest::AddPoster(transaction, testDb, id);
        }
        EXPECT_TRUE(service.Delete(transaction, gone));
        EXPECT_FALSE(service.Load(transaction, gone).has_value());
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT string_agg(table_item_id::text, ',') FROM table_item_photos WHERE table_name = 'videos'"),
            std::to_string(kept));
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue("SELECT count(*) FROM source_photos"), "1");
        EXPECT_FALSE(service.Delete(transaction, gone));
    });
}

}  // namespace
}  // namespace Video
