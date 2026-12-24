#include "endpoints/manage_videos.h"

#include <memory>
#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/video/video_instructor_source.h"
#include "endpoints/video_endpoint_test_support.h"
#include "sql_util/table_helpers/video_table_test_support.h"
#include "test/src/util/database_test_helper.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"

namespace Endpoints {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using namespace VideoTest;

std::string S(int64_t id) { return std::to_string(id); }

// Everything about a video that a save can change, as one line.
std::string Snapshot(Transaction& transaction, int64_t videoId) {
    return transaction.RunSqlStatementReturningOneValue(
        "SELECT v.title || '|' || v.description || '|' || v.status || '|' || v.visibility || '|' "
        "|| COALESCE(v.duration_ms::text, '-') || '|' "
        "|| COALESCE((SELECT string_agg(permission_id::text, ',' ORDER BY permission_id) "
        "FROM video_access_permissions WHERE video_id = v.id), '') || '|' "
        "|| COALESCE((SELECT external_ref FROM video_sources WHERE video_id = v.id AND is_primary), '') "
        "|| '|' || COALESCE((SELECT string_agg(person_id::text, ',' ORDER BY sort_order) "
        "FROM video_instructors WHERE video_id = v.id), '') || '|' "
        "|| COALESCE((SELECT name::text FROM video_categories WHERE id = v.category_id), '') || '|' "
        "|| COALESCE((SELECT string_agg(t.name::text, ',' ORDER BY t.name) "
        "FROM video_tag_assignments a JOIN video_tags t ON t.id = a.tag_id "
        "WHERE a.video_id = v.id), '') FROM videos v WHERE v.id = $1::bigint",
        S(videoId));
}

class TheseCanTeach : public Video::VideoInstructorSource {
public:
    explicit TheseCanTeach(std::vector<int64_t> ids) : ids_(std::move(ids)) {}
    std::vector<int64_t> GetInstructorPersonIds(Transaction&, DatabaseHelper) const override {
        return ids_;
    }

private:
    std::vector<int64_t> ids_;
};

constexpr const char* kPlainVideo =
    R"("title":"Morning flow","description":"Slow","source_url":"https://youtu.be/00123456789",)"
    R"("status":"ready","visibility":"public","duration_ms":61000)";

// A save that leaves out the new fields changes none of them: the creator app
// publishes through these routes and doesn't know them.
TEST(VideoInstructorEditTest, ASaveWithoutTheNewFieldsLeavesThemAlone) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EditLeftAlone", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t jenn = AddNamedPerson(transaction, testDb, "edit-jenn@example.com", "Jenn", "Bruyer");
        const int64_t pj = AddNamedPerson(transaction, testDb, "edit-pj@example.com", "PJ", "Perry");
        endpointHelper.GetWebApp().SetService<Video::VideoInstructorSource>(
            std::make_shared<TheseCanTeach>(std::vector<int64_t>{ jenn, pj }));
        const int64_t rope = AddCategory(transaction, testDb, "Rope");
        SignInAsManager(endpointHelper, transaction, "edit-manager@example.com");

        // Who can be chosen, by name and nothing else.
        crow::response response = Get(endpointHelper, "/api/video_instructor_choices");
        ASSERT_EQ(response.code, 200) << response.body;
        EXPECT_EQ(Parse(response)["items"].GetArray().size(), 2u);
        EXPECT_EQ(Parse(response)["items"][0]["name"].Get<std::string>(), "Jenn Bruyer");
        EXPECT_THAT(response.body, testing::Not(HasSubstr("@example.com")));

        response = Post(endpointHelper, "/api/video_create", std::string("{") + kPlainVideo
            + R"(,"instructor_person_ids":[)" + S(pj) + "," + S(jenn) + R"(],"category_id":)" + S(rope)
            + R"(,"tag_names":["Handstand"," rope "]})");
        ASSERT_EQ(response.code, 200) << response.body;
        const int64_t video = Parse(response)["id"].Get<int64_t>();
        const std::string filed = "|" + S(pj) + "," + S(jenn) + "|Rope|Handstand,rope";
        EXPECT_THAT(Snapshot(transaction, video), HasSubstr(filed));

        // The same save as the creator app sends it: only the older fields.
        response = Post(endpointHelper, "/api/video_update",
            R"({"id":)" + S(video) + R"(,"title":"Renamed","source_url":"https://youtu.be/00123456789",)"
            R"("status":"ready","visibility":"public"})");
        ASSERT_EQ(response.code, 200) << response.body;
        EXPECT_EQ(Snapshot(transaction, video), "Renamed||ready|public|-||00123456789" + filed);
        // Null is left out for the two lists, and none for the category.
        response = Post(endpointHelper, "/api/video_update",
            R"({"id":)" + S(video) + "," + kPlainVideo
            + R"(,"instructor_person_ids":null,"tag_names":null,"category_id":null})");
        ASSERT_EQ(response.code, 200) << response.body;
        EXPECT_THAT(Snapshot(transaction, video),
            HasSubstr("|" + S(pj) + "," + S(jenn) + "||Handstand,rope"));
        // Empty lists clear them.
        response = Post(endpointHelper, "/api/video_update",
            R"({"id":)" + S(video) + "," + kPlainVideo + R"(,"instructor_person_ids":[],"tag_names":[]})");
        ASSERT_EQ(response.code, 200) << response.body;
        EXPECT_EQ(Snapshot(transaction, video), "Morning flow|Slow|ready|public|61000||00123456789|||");
        // A video made without them has none.
        response = Post(endpointHelper, "/api/video_create", std::string("{") + kPlainVideo + "}");
        EXPECT_THAT(Snapshot(transaction, Parse(response)["id"].Get<int64_t>()), HasSubstr("|||"));

        // Shapes, and a person the app doesn't offer.
        const std::vector<std::pair<std::string, std::string>> refused = {
            { R"("instructor_person_ids":"jenn")", "instructor_person_ids" },
            { R"("instructor_person_ids":[)" + S(video + 100000) + "]", "instructor_person_ids" },
            { R"("category_id":"rope")", "category_id" },
            { R"("category_id":999999)", "category_id" },
            { R"("tag_names":"one")", "tag_names" },
            { R"("tag_names":[1])", "tag_names" },
            { R"("tag_names":[""])", "tag_names" },
        };
        for (const auto& [fieldJson, field] : refused) {
            response = Post(endpointHelper, "/api/video_update",
                R"({"id":)" + S(video) + "," + kPlainVideo + "," + fieldJson + "}");
            EXPECT_EQ(response.code, 400) << fieldJson;
            EXPECT_THAT(response.body, HasSubstr(field)) << fieldJson;
        }
        EXPECT_EQ(Snapshot(transaction, video), "Morning flow|Slow|ready|public|61000||00123456789|||");
    });
}

// Without manage_videos, an instructor edits the videos they're in: the title,
// description, category, tags and chapters, and nothing else.
TEST(VideoInstructorEditTest, AnInstructorChangesWhatTheyMayAndIsRefusedTheRest) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EditInstructor", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t owner = AddPerson(transaction, testDb, "instructor-owner@example.com");
        const int64_t colleague = AddPerson(transaction, testDb, "instructor-colleague@example.com");
        const int64_t gold = AddPermission(transaction, testDb, "instructor_gold");
        const int64_t rope = AddCategory(transaction, testDb, "Rope");
        const int64_t fabric = AddCategory(transaction, testDb, "Fabric");
        const int64_t teacher =
            endpointHelper.SignInAsNewPerson(transaction, "instructor-teacher@example.com");
        // The app would offer both as instructors; that gives the teacher no
        // say over who teaches a video.
        endpointHelper.GetWebApp().SetService<Video::VideoInstructorSource>(
            std::make_shared<TheseCanTeach>(std::vector<int64_t>{ teacher, colleague }));
        const int64_t theirs = AddPlayableVideo(transaction, testDb, owner, "Theirs");
        const int64_t someoneElses = AddPlayableVideo(transaction, testDb, owner, "Someone else's");
        FileVideo(transaction, testDb, theirs, { teacher }, rope, { "Old" });
        FileVideo(transaction, testDb, someoneElses, { colleague }, rope, { "Old" });
        const std::string theirsBefore = Snapshot(transaction, theirs);
        const std::string someoneElsesBefore = Snapshot(transaction, someoneElses);
        const auto update = [&](int64_t video, const std::string& fields) {
            return Post(endpointHelper, "/api/video_update",
                R"({"id":)" + S(video) + R"(,"title":"Changed","description":"By the teacher")"
                    + (fields.empty() ? "" : "," + fields) + "}");
        };

        // Every field an instructor may not change, each differing from what the
        // video has: refused on their own video, and on someone else's.
        const std::vector<std::pair<std::string, std::string>> notTheirsToChange = {
            { R"("status":"draft")", "status" },
            { R"("status":"archived")", "status" },
            { R"("visibility":"private")", "visibility" },
            { R"("visibility":"permission","permission_ids":[)" + S(gold) + "]", "visibility" },
            { R"("permission_ids":[)" + S(gold) + "]", "permission_ids" },
            { R"("source_url":"https://youtu.be/dQw4w9WgXcQ")", "source_url" },
            { R"("source_url":"")", "source_url" },
            { R"("duration_ms":5000)", "duration_ms" },
            { R"("instructor_person_ids":[])", "instructor_person_ids" },
            { R"("instructor_person_ids":[)" + S(teacher) + "," + S(colleague) + "]",
              "instructor_person_ids" },
        };
        for (const auto& [fields, field] : notTheirsToChange) {
            crow::response response = update(theirs, fields);
            EXPECT_EQ(response.code, 403) << fields;
            EXPECT_THAT(response.body, HasSubstr(std::string("can change ") + field)) << fields;
            EXPECT_EQ(update(someoneElses, fields).code, 403) << fields;
        }
        // Someone else's video isn't theirs to change at all, nor one that isn't there.
        EXPECT_EQ(update(someoneElses, "").code, 403);
        EXPECT_EQ(update(someoneElses, R"("category_id":)" + S(fabric)).code, 403);
        EXPECT_EQ(update(someoneElses, R"("tag_names":["Taken"])").code, 403);
        EXPECT_EQ(update(999999, "").code, 403);
        EXPECT_EQ(Post(endpointHelper, "/api/video_update", R"({"title":"No id"})").code, 403);
        EXPECT_EQ(Post(endpointHelper, "/api/video_update", "not json").code, 403);
        // They add none, delete none and share none, their own included.
        EXPECT_EQ(Post(endpointHelper, "/api/video_create", std::string("{") + kPlainVideo + "}").code, 403);
        for (int64_t video : { theirs, someoneElses }) {
            EXPECT_EQ(Post(endpointHelper, "/api/video_delete", R"({"id":)" + S(video) + "}").code, 403);
            EXPECT_EQ(Post(endpointHelper, "/api/video_share_link_create",
                R"({"video_id":)" + S(video) + R"(,"expires_in_days":1})").code, 403);
            EXPECT_EQ(Get(endpointHelper, "/api/video_share_links/" + S(video)).code, 403);
        }
        EXPECT_EQ(Post(endpointHelper, "/api/video_share_link_revoke", R"({"id":1})").code, 403);
        EXPECT_EQ(Get(endpointHelper, "/api/manage_videos").code, 403);
        EXPECT_EQ(Post(endpointHelper, "/api/video_chapters_save",
            R"({"video_id":)" + S(someoneElses) + R"(,"chapters":[]})").code, 403);
        EXPECT_EQ(Post(endpointHelper, "/api/video_chapter_kind_save", R"({"name":"Theirs"})").code, 403);
        // Nothing of either video moved.
        EXPECT_EQ(Snapshot(transaction, theirs), theirsBefore);
        EXPECT_EQ(Snapshot(transaction, someoneElses), someoneElsesBefore);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT (SELECT count(*) FROM videos) + (SELECT count(*) FROM video_share_links)"), "2");

        // What they may: the title, description, category and tags.
        crow::response response = update(theirs,
            R"("category_id":)" + S(fabric) + R"(,"tag_names":["Handstand","New"])");
        ASSERT_EQ(response.code, 200) << response.body;
        EXPECT_EQ(Snapshot(transaction, theirs),
            "Changed|By the teacher|ready|public|-||00123456789|" + S(teacher) + "|Fabric|Handstand,New");
        // The whole form sent back, the manager's fields as they are, is fine:
        // the same address in YouTube's other form too.
        response = Post(endpointHelper, "/api/video_update",
            R"({"id":)" + S(theirs) + R"(,"title":"Again","description":"",)"
            R"("source_url":"https://www.youtube.com/watch?v=00123456789","status":"ready",)"
            R"("visibility":"public","permission_ids":[],"duration_ms":null,)"
            R"("instructor_person_ids":[)" + S(teacher) + R"(],"category_id":null,"tag_names":[]})");
        ASSERT_EQ(response.code, 200) << response.body;
        EXPECT_EQ(Snapshot(transaction, theirs),
            "Again||ready|public|-||00123456789|" + S(teacher) + "||");
        // What a video needs is still asked of them.
        EXPECT_EQ(Post(endpointHelper, "/api/video_update",
            R"({"id":)" + S(theirs) + R"(,"title":""})").code, 400);
        EXPECT_EQ(update(theirs, R"("category_id":999999)").code, 400);

        // Their video's chapters, and the kinds to choose from.
        EXPECT_EQ(Post(endpointHelper, "/api/video_chapters_save",
            R"({"video_id":)" + S(theirs) + R"(,"chapters":[{"start_ms":0,"title":"Start"}]})").code, 200);
        EXPECT_EQ(Get(endpointHelper, "/api/video_chapter_kinds").code, 200);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT count(*) FROM video_chapters WHERE video_id = " + S(theirs)), "1");

        // A video limited to a permission: the limit is kept through their save.
        LimitToPermission(transaction, testDb, theirs, gold);
        transaction.RunSqlStatement("UPDATE videos SET duration_ms = 61000, status = 'archived'");
        ASSERT_EQ(update(theirs, "").code, 200);
        EXPECT_EQ(Snapshot(transaction, theirs),
            "Changed|By the teacher|archived|permission|61000|" + S(gold) + "|00123456789|"
                + S(teacher) + "||");
        EXPECT_EQ(update(theirs, R"("visibility":"public")").code, 403);
        EXPECT_EQ(update(theirs, R"("permission_ids":[])").code, 403);
        EXPECT_EQ(update(theirs, R"("duration_ms":null)").code, 403);

        // Taken off the video, they change nothing of it.
        FileVideo(transaction, testDb, theirs, { colleague }, 0, {});
        EXPECT_EQ(update(theirs, "").code, 403);
        SignOut(endpointHelper);
        EXPECT_EQ(update(theirs, "").code, 401);
    });
}

TEST(VideoInstructorEditTest, AnInstructorSetsThePosterOfAVideoTheyAreIn) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PosterInstructor", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t owner = AddPerson(transaction, testDb, "poster-owner@example.com");
        const int64_t colleague = AddPerson(transaction, testDb, "poster-colleague@example.com");
        const int64_t theirs = AddPlayableVideo(transaction, testDb, owner, "Theirs");
        const int64_t someoneElses = AddPlayableVideo(transaction, testDb, owner, "Someone else's");
        const int64_t oldPoster = AddPoster(transaction, testDb, theirs);
        const int64_t othersPoster = AddPoster(transaction, testDb, someoneElses);
        // A whole PNG of one pixel.
        const unsigned char png[] = {
            0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48,
            0x44, 0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00,
            0x00, 0x1f, 0x15, 0xc4, 0x89, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x44, 0x41, 0x54, 0x78,
            0xda, 0x63, 0x64, 0x60, 0xf8, 0x5f, 0x0f, 0x00, 0x02, 0x87, 0x01, 0x80, 0xeb, 0x47,
            0xba, 0x92, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82,
        };
        const std::string image(reinterpret_cast<const char*>(png), sizeof(png));
        const auto posterOf = [&](int64_t video) {
            return transaction.RunSqlStatementReturningOneValue(
                "SELECT COALESCE(string_agg(source_photo_id::text, ','), '') FROM table_item_photos "
                "WHERE table_name = 'videos' AND table_item_id = $1::bigint", S(video));
        };

        // Signed out: 401, and nothing changes.
        EXPECT_EQ(Post(endpointHelper, "/api/video_poster/" + S(theirs) + "/png", image).code, 401);

        const int64_t teacher =
            endpointHelper.SignInAsNewPerson(transaction, "poster-teacher@example.com");
        // Not yet in the video: refused, as for someone else's video.
        EXPECT_EQ(Post(endpointHelper, "/api/video_poster/" + S(theirs) + "/png", image).code, 403);
        EXPECT_EQ(posterOf(theirs), S(oldPoster));
        FileVideo(transaction, testDb, theirs, { teacher }, 0, {});
        FileVideo(transaction, testDb, someoneElses, { colleague }, 0, {});

        EXPECT_EQ(Post(endpointHelper, "/api/video_poster/" + S(someoneElses) + "/png", image).code, 403);
        EXPECT_EQ(posterOf(someoneElses), S(othersPoster));
        EXPECT_EQ(Post(endpointHelper, "/api/video_poster/" + S(theirs) + "/gif", image).code, 400);
        EXPECT_EQ(Post(endpointHelper, "/api/video_poster/" + S(theirs) + "/png", "").code, 400);
        EXPECT_EQ(Post(endpointHelper, "/api/video_poster/" + S(theirs) + "/png", "not an image").code, 400);
        EXPECT_EQ(posterOf(theirs), S(oldPoster));

        // Their own: the new poster takes the old one's place.
        crow::response response = Post(endpointHelper, "/api/video_poster/" + S(theirs) + "/png", image);
        ASSERT_EQ(response.code, 200) << response.body;
        const int64_t newPoster = Parse(response)["poster_photo_id"].Get<int64_t>();
        EXPECT_NE(newPoster, oldPoster);
        EXPECT_EQ(posterOf(theirs), S(newPoster));
        EXPECT_EQ(Parse(Get(endpointHelper, "/api/video/" + S(theirs)))["poster_photo_id"].Get<int64_t>(),
            newPoster);

        // Whoever manages videos sets any video's, and a video that isn't there is a 404.
        SignInAsManager(endpointHelper, transaction, "poster-manager@example.com");
        response = Post(endpointHelper, "/api/video_poster/" + S(someoneElses) + "/png", image);
        ASSERT_EQ(response.code, 200) << response.body;
        EXPECT_EQ(posterOf(someoneElses), S(Parse(response)["poster_photo_id"].Get<int64_t>()));
        EXPECT_EQ(Post(endpointHelper, "/api/video_poster/999999999/png", image).code, 404);

        // The site's limit on an upload holds here too, and the poster stays.
        const std::string before = posterOf(someoneElses);
        endpointHelper.GetSecretsHelper()->AddSecret(
            transaction, Secrets::kImageMaxUploadBytes, std::to_string(image.size() - 1));
        response = Post(endpointHelper, "/api/video_poster/" + S(someoneElses) + "/png", image);
        EXPECT_EQ(response.code, 400);
        EXPECT_THAT(response.body, HasSubstr("maximum upload size"));
        EXPECT_EQ(posterOf(someoneElses), before);
    });
}

TEST(VideoInstructorEditTest, AnAppThatNamesNoInstructorsOffersNone) {
    ServerConfigScope scope;
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("NoInstructorSource", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t someone = AddPerson(transaction, testDb, "nosource-someone@example.com");
        SignInAsManager(endpointHelper, transaction, "nosource-manager@example.com");

        const crow::response response = Get(endpointHelper, "/api/video_instructor_choices");
        ASSERT_EQ(response.code, 200) << response.body;
        const Json::Value parsed = Parse(response);
        EXPECT_TRUE(parsed["items"].GetArray().empty());

        // And nobody can be made one.
        const crow::response refused = Post(endpointHelper, "/api/video_create",
            std::string("{") + kPlainVideo + R"(,"instructor_person_ids":[)" + S(someone) + "]}");
        EXPECT_EQ(refused.code, 400);
        EXPECT_THAT(refused.body, HasSubstr("instructor_person_ids"));
    });
}

}  // namespace
}  // namespace Endpoints
