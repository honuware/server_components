#include "business_logic/live/live_session_service.h"

#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/video/access_rule.h"
#include "sql_util/table_helpers/live_signals.h"
#include "sql_util/table_helpers/live_table_test_support.h"
#include "sql_util/table_helpers/video_table_test_support.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/test_clock.h"

namespace Live {
namespace {

using namespace LiveTest;
using ::testing::ElementsAre;
using Outcome = LiveSessionResult::Outcome;

LiveSessionInput GoodInput() {
    LiveSessionInput input;
    input.title = "  Evening session ";
    input.description = "Line one\nLine two";
    input.scheduledStartAtUs = kStart;
    input.sourceUrl = "https://youtu.be/00123456789";
    input.visibility = "public";
    return input;
}

int64_t AddPermission(Transaction& transaction, const std::string& name) {
    return std::stoll(transaction.RunSqlStatementReturningOneValue(
        "INSERT INTO permissions (name, description) VALUES ($1, 'x') RETURNING id", name));
}

Video::VideoViewer Viewer(int64_t personId, std::set<int64_t> permissionIds = {}) {
    Video::VideoViewer viewer;
    viewer.personId = personId;
    viewer.permissionIds = std::move(permissionIds);
    return viewer;
}

TEST(LiveSessionServiceTest, EveryPairOfStatuses) {
    const std::set<std::pair<std::string, std::string>> allowed = {
        { "scheduled", "live" }, { "scheduled", "cancelled" }, { "live", "ended" } };
    for (const std::string& from : { "scheduled", "live", "ended", "cancelled", "", "paused" }) {
        for (const std::string& to : { "scheduled", "live", "ended", "cancelled", "", "paused" }) {
            EXPECT_EQ(LiveSessionService::CanMove(from, to), allowed.count({ from, to }) == 1)
                << from << " to " << to;
        }
    }
}

// The same for a session as for a published video that belongs to nobody, for every
// visibility and every kind of viewer.
TEST(LiveSessionServiceTest, EveryVisibilityFollowsTheVideosRule) {
    Video::VideoViewer admin = Viewer(3);
    admin.isAdmin = true;
    Video::VideoViewer manager = Viewer(4);
    manager.holdsManageVideos = true;
    const std::map<std::string, Video::VideoViewer> viewers = {
        { "signed out", {} }, { "signed in", Viewer(1) }, { "holder", Viewer(2, { 10 }) },
        { "other holder", Viewer(5, { 11 }) }, { "admin", admin }, { "manager", manager } };
    const std::map<std::string, std::set<std::string>> mayWatch = {
        { "private", {} }, { "link", {} }, { "unheard of", {} },
        { "signed_in", { "signed in", "holder", "other holder" } },
        { "permission", { "holder" } },
        { "public", { "signed out", "signed in", "holder", "other holder" } } };
    for (const auto& [visibility, those] : mayWatch) {
        LiveSessionRecord session;
        session.visibility = visibility;
        session.permissionIds = { 10 };
        for (const auto& [name, viewer] : viewers) {
            const bool expected = those.count(name) == 1 || name == "admin" || name == "manager";
            EXPECT_EQ(LiveSessionService::CanView(viewer, session), expected)
                << visibility << ", " << name;
            EXPECT_EQ(Video::MayWatch(viewer, { std::nullopt, true, visibility, { 10 } }), expected)
                << visibility << ", " << name;
        }
    }
}

TEST(LiveSessionServiceTest, CreatesAndUpdates) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveServiceSave", [&](Transaction& transaction) {
        LiveSessionService service(testDb.GetDatabaseHelper());
        const int64_t gold = AddPermission(transaction, "live_gold");
        const LiveSessionResult created = service.Create(transaction, GoodInput());
        ASSERT_EQ(created.outcome, Outcome::Saved) << created.message;
        LiveSessionRecord session = *service.Load(transaction, created.id);
        EXPECT_EQ(session.title, "Evening session");
        EXPECT_EQ(session.description, "Line one\nLine two");
        EXPECT_EQ(session.status, "scheduled");
        EXPECT_EQ(session.provider, "youtube");
        EXPECT_EQ(session.broadcastId, "00123456789");

        service.Start(transaction, created.id);
        LiveSessionInput input = GoodInput();
        input.sourceUrl = "";
        input.visibility = "permission";
        input.permissionIds = { gold, gold };
        EXPECT_EQ(service.Update(transaction, created.id, input).outcome, Outcome::Saved);
        session = *service.Load(transaction, created.id);
        EXPECT_EQ(session.status, "live");
        EXPECT_EQ(session.provider, "");
        EXPECT_EQ(session.broadcastId, "");
        EXPECT_THAT(session.permissionIds, ElementsAre(gold));
        // Back to public leaves no permission behind.
        EXPECT_EQ(service.Update(transaction, created.id, GoodInput()).outcome, Outcome::Saved);
        EXPECT_TRUE(service.Load(transaction, created.id)->permissionIds.empty());

        EXPECT_EQ(service.Update(transaction, created.id + 1000, GoodInput()).outcome, Outcome::NotFound);
        EXPECT_FALSE(service.Load(transaction, created.id + 1000).has_value());
    });
}

TEST(LiveSessionServiceTest, RefusesWhatIsWrongNamingTheField) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveServiceInvalid", [&](Transaction& transaction) {
        LiveSessionService service(testDb.GetDatabaseHelper());
        const int64_t gold = AddPermission(transaction, "live_gold");
        const int64_t existing = service.Create(transaction, GoodInput()).id;
        const auto expectRefused = [&](const std::string& field, auto change) {
            LiveSessionInput input = GoodInput();
            change(input);
            for (const LiveSessionResult& result : {
                     service.Create(transaction, input), service.Update(transaction, existing, input) }) {
                EXPECT_EQ(result.outcome, Outcome::Invalid) << field;
                EXPECT_EQ(result.field, field);
                EXPECT_FALSE(result.message.empty());
            }
        };
        expectRefused("title", [](LiveSessionInput& input) { input.title = "  "; });
        expectRefused("title", [](LiveSessionInput& input) { input.title = std::string(201, 'a'); });
        expectRefused("title", [](LiveSessionInput& input) { input.title = "a\nb"; });
        expectRefused("title", [](LiveSessionInput& input) { input.title = "\xff"; });
        expectRefused("description", [](LiveSessionInput& input) { input.description = std::string(5001, 'a'); });
        expectRefused("scheduled_start_at", [](LiveSessionInput& input) { input.scheduledStartAtUs.reset(); });
        expectRefused("scheduled_start_at", [](LiveSessionInput& input) { input.scheduledStartAtUs = 0; });
        expectRefused("scheduled_start_at", [](LiveSessionInput& input) { input.scheduledStartAtUs = INT64_MAX; });
        expectRefused("source_url", [](LiveSessionInput& input) { input.sourceUrl = "https://vimeo.com/1"; });
        expectRefused("visibility", [](LiveSessionInput& input) { input.visibility = ""; });
        expectRefused("visibility", [](LiveSessionInput& input) { input.visibility = "everyone"; });
        expectRefused("permission_ids", [](LiveSessionInput& input) { input.visibility = "permission"; });
        expectRefused("permission_ids", [&](LiveSessionInput& input) { input.permissionIds = { gold }; });
        expectRefused("permission_ids", [&](LiveSessionInput& input) {
            input.visibility = "permission";
            input.permissionIds = { gold, gold + 1000 };
        });
        EXPECT_EQ(CountRows(transaction, "live_sessions"), 1);
    });
}

TEST(LiveSessionServiceTest, ReadsABroadcastsAddress) {
    for (const char* address : {
             "https://www.youtube.com/live/00123456789", "https://youtube.com/live/00123456789?feature=share",
             "https://youtu.be/00123456789", "https://www.youtube.com/watch?v=00123456789" }) {
        EXPECT_EQ(BroadcastIdFromAddress(address), "00123456789") << address;
    }
    for (const char* address : {
             "", "00123456789 or so", "https://youtube.com.example.com/live/00123456789",
             "https://example.com/live/00123456789", "https://www.youtube.com/live/",
             "https://www.youtube.com/live/short", "javascript:alert(1)//youtube.com/live/00123456789",
             "https://user@example.com/live/00123456789", "https://example.com/video.mp4" }) {
        EXPECT_EQ(BroadcastIdFromAddress(address), "") << address;
    }
}

TEST(LiveSessionServiceTest, MovesThroughItsStatusesAndNeverBack) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveServiceMoves", [&](Transaction& transaction) {
        LiveSessionService service(testDb.GetDatabaseHelper());
        using MoveIt = LiveSessionResult (LiveSessionService::*)(Transaction&, int64_t);
        const std::map<std::string, MoveIt> moves = { { "live", &LiveSessionService::Start },
            { "ended", &LiveSessionService::End }, { "cancelled", &LiveSessionService::Cancel } };
        for (const std::string& from : { "scheduled", "live", "ended", "cancelled" }) {
            for (const auto& [to, move] : moves) {
                const int64_t id = AddSession(transaction, testDb, from + to, from);
                const LiveSessionResult result = (service.*move)(transaction, id);
                const bool moved = LiveSessionService::CanMove(from, to) || from == to;
                EXPECT_EQ(result.outcome, moved ? Outcome::Saved : Outcome::Refused) << from << to;
                EXPECT_EQ(result.message.empty(), moved);
                EXPECT_EQ(service.Load(transaction, id)->status, moved ? to : from) << from << to;
            }
        }
        for (const auto& [to, move] : moves) {
            EXPECT_EQ((service.*move)(transaction, 999999999).outcome, Outcome::NotFound) << to;
        }
    });
}

TEST(LiveSessionServiceTest, EndingTwiceKeepsTheFirstTime) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveServiceTwice", [&](Transaction& transaction) {
        LiveSessionService service(testDb.GetDatabaseHelper());
        const int64_t id = AddSession(transaction, testDb, "One", "scheduled");
        {
            ScopedTestClock clock(transaction, kStart);
            service.Start(transaction, id);
            service.End(transaction, id);
        }
        const LiveSessionRecord first = *service.Load(transaction, id);
        ASSERT_TRUE(first.startedAtUs.has_value());
        ASSERT_TRUE(first.endedAtUs.has_value());
        ScopedTestClock later(transaction, kStart + 3600LL * 1000000);
        EXPECT_EQ(service.End(transaction, id).outcome, Outcome::Saved);
        EXPECT_EQ(service.Load(transaction, id)->endedAtUs, first.endedAtUs);
        EXPECT_EQ(service.Load(transaction, id)->startedAtUs, first.startedAtUs);
    });
}

TEST(LiveSessionServiceTest, EndingAndCancellingTakeTheGuestsOff) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveServiceCloses", [&](Transaction& transaction) {
        LiveSessionService service(testDb.GetDatabaseHelper());
        const int64_t bystander = AddSession(transaction, testDb, "Another");
        const int64_t host = AddPerson(transaction, testDb, "host@example.com");
        const auto connect = [&](int64_t session, const std::string& email) {
            const int64_t guest = AddParticipant(transaction, testDb, session,
                AddPerson(transaction, testDb, email), "invited");
            TableHelpers::LiveGuestViewKeys(testDb.GetDatabaseHelper())
                .AddKey(transaction, guest, "hash-" + email, host);
            TableHelpers::LiveSignals(testDb.GetDatabaseHelper()).AddSignal(transaction, {
                { "live_session_id", std::to_string(session) },
                { "participant_id", std::to_string(guest) },
                { "sender", "guest" }, { "recipient", "host" }, { "kind", "offer" }, { "body", "x" } });
            return guest;
        };
        const int64_t other = connect(bystander, "other@example.com");
        const int64_t ended = AddSession(transaction, testDb, "Ended", "live");
        const int64_t endedGuest = connect(ended, "ended@example.com");
        const int64_t cancelled = AddSession(transaction, testDb, "Cancelled", "scheduled");
        const int64_t cancelledGuest = connect(cancelled, "cancelled@example.com");
        service.End(transaction, ended);
        service.Cancel(transaction, cancelled);
        EXPECT_EQ(StatusOf(transaction, endedGuest), "left");
        EXPECT_EQ(StatusOf(transaction, cancelledGuest), "left");
        EXPECT_EQ(StatusOf(transaction, other), "invited");
        EXPECT_EQ(CountRows(transaction, "live_signals"), 1);
        EXPECT_EQ(CountRows(transaction, "live_guest_view_keys WHERE revoked_at IS NULL"), 1);
    });
}

TEST(LiveSessionServiceTest, TheRecordingOnlyAfterTheEnd) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveServiceRecording", [&](Transaction& transaction) {
        LiveSessionService service(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "owner@example.com");
        const int64_t video = VideoTest::AddVideo(transaction, testDb, owner, "V", "ready", "public");
        for (const std::string& status : { "scheduled", "live", "cancelled" }) {
            const int64_t id = AddSession(transaction, testDb, status, status);
            EXPECT_EQ(service.AttachRecording(transaction, id, video).outcome, Outcome::Refused) << status;
        }
        const int64_t id = AddSession(transaction, testDb, "Over", "ended");
        const LiveSessionResult missing = service.AttachRecording(transaction, id, video + 1000);
        EXPECT_EQ(missing.outcome, Outcome::Invalid);
        EXPECT_EQ(missing.field, "video_id");
        EXPECT_EQ(service.AttachRecording(transaction, id, video).outcome, Outcome::Saved);
        EXPECT_EQ(service.Load(transaction, id)->videoId, video);
        EXPECT_EQ(service.AttachRecording(transaction, id, std::nullopt).outcome, Outcome::Saved);
        EXPECT_FALSE(service.Load(transaction, id)->videoId.has_value());
        EXPECT_EQ(service.AttachRecording(transaction, id + 1000, video).outcome, Outcome::NotFound);
    });
}

TEST(LiveSessionServiceTest, ListsWhatTheViewerMayWatch) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LiveServiceList", [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kStart);
        LiveSessionService service(testDb.GetDatabaseHelper());
        const int64_t gold = AddPermission(transaction, "live_gold");
        for (const char* visibility : { "private", "link", "signed_in", "public" }) {
            AddSession(transaction, testDb, visibility, "live", visibility);
        }
        LiveSessionInput input = GoodInput();
        input.title = "permission";
        input.visibility = "permission";
        input.permissionIds = { gold };
        service.Create(transaction, input);
        AddSession(transaction, testDb, "over", "ended");
        const auto titles = [&](const Video::VideoViewer& viewer) {
            std::set<std::string> found;
            for (const LiveSessionRecord& session : service.ListFor(transaction, viewer)) {
                found.insert(session.title);
            }
            return found;
        };
        Video::VideoViewer manager = Viewer(3);
        manager.holdsManageVideos = true;
        EXPECT_EQ(titles({}), (std::set<std::string>{ "public" }));
        EXPECT_EQ(titles(Viewer(1)), (std::set<std::string>{ "public", "signed_in" }));
        EXPECT_EQ(titles(Viewer(2, { gold })), (std::set<std::string>{ "public", "signed_in", "permission" }));
        EXPECT_EQ(titles(manager).size(), 5u);
        EXPECT_EQ(service.ListAll(transaction).size(), 6u);
    });
}

}  // namespace
}  // namespace Live
