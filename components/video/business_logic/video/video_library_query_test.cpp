#include "business_logic/video/video_library_query.h"

#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "sql_util/table_helpers/video_saves.h"
#include "sql_util/table_helpers/video_table_test_support.h"
#include "sql_util/table_helpers/video_tags.h"
#include "sql_util/table_helpers/video_watches.h"
#include "test/src/util/counting_transaction.h"
#include "test/src/util/database_test_helper.h"

namespace Video {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using TableHelpers::VideosFilter;
using namespace VideoTest;

VideosFilter Visitor() { return VideosFilter::ForViewer(std::nullopt, false, {}); }
VideosFilter Member(int64_t personId, std::vector<int64_t> permissionIds = {}) {
    return VideosFilter::ForViewer(personId, false, std::move(permissionIds));
}

VideoLibraryQuery QueryFor(
    TestDatabaseUtil& testDb, VideosFilter viewer, VideoLibrarySettings settings = {}) {
    return VideoLibraryQuery(testDb.GetDatabaseHelper(), std::move(viewer), std::move(settings));
}

LibraryRequest Stack(std::vector<StackLevel> levels, std::vector<int64_t> open = {}) {
    LibraryRequest request;
    request.levels = std::move(levels);
    request.open = std::move(open);
    return request;
}

// "Name:count" for each group, in the order given.
std::vector<std::string> Described(const std::vector<LibraryGroup>& groups) {
    std::vector<std::string> described;
    for (const LibraryGroup& group : groups) {
        described.push_back(group.name + ":" + std::to_string(group.videoCount));
    }
    return described;
}

std::vector<std::string> Titles(const LibraryPage& page) {
    std::vector<std::string> titles;
    for (const VideoRecord& video : page.videos) {
        titles.push_back(video.title);
    }
    return titles;
}

// Mason's library: Jenn and PJ teach Rope and Fabric, and one video is for
// holders of a permission only, with a teacher, category and tag of its own.
struct Library {
    int64_t jenn = 0, pj = 0, hiddenTeacher = 0;
    int64_t rope = 0, fabric = 0, hiddenCategory = 0;
    int64_t handstand = 0, progression = 0, secretTag = 0;
    int64_t permission = 0;
    int64_t jennRopeMarch = 0, jennFabricMarch = 0, pjRopeLastYear = 0, bothRopeApril = 0;
    int64_t hidden = 0;
};

Library MakeLibrary(Transaction& transaction, TestDatabaseUtil& testDb) {
    Library library;
    library.jenn = AddNamedPerson(transaction, testDb, "jenn@example.com", "Jenn", "Bruyer");
    library.pj = AddNamedPerson(transaction, testDb, "pj@example.com", "PJ", "Perry");
    library.hiddenTeacher =
        AddNamedPerson(transaction, testDb, "hidden@example.com", "Hidden", "Teacher");
    library.rope = AddCategory(transaction, testDb, "Rope");
    library.fabric = AddCategory(transaction, testDb, "Fabric");
    library.hiddenCategory = AddCategory(transaction, testDb, "Members only");
    library.permission = AddPermission(transaction, testDb, "watch_member_videos");
    const int64_t owner = AddPerson(transaction, testDb, "library-owner@example.com");
    const auto add = [&](const char* title, std::vector<int64_t> instructors, int64_t category,
                         std::vector<std::string> tags, const char* addedAt) {
        const int64_t video = AddVideo(transaction, testDb, owner, title);
        FileVideo(transaction, testDb, video, instructors, category, tags);
        SetAddedAt(transaction, video, addedAt);
        return video;
    };
    library.jennRopeMarch = add("Jenn rope March", { library.jenn }, library.rope,
        { "Handstand", "Beginner Handstand Progression" }, "2026-03-10 12:00:00+00");
    library.jennFabricMarch = add("Jenn fabric March", { library.jenn }, library.fabric,
        { "Handstand", "Beginner Handstand Progression" }, "2026-03-12 12:00:00+00");
    library.pjRopeLastYear = add("PJ rope last year", { library.pj }, library.rope,
        { "Handstand", "Rope basics" }, "2025-11-02 12:00:00+00");
    library.bothRopeApril = add("Both rope April", { library.jenn, library.pj }, library.rope,
        {}, "2026-04-01 12:00:00+00");
    library.hidden = add("Members only flow", { library.pj, library.hiddenTeacher },
        library.hiddenCategory, { "Handstand", "Secret sequence" }, "2026-04-02 12:00:00+00");
    LimitToPermission(transaction, testDb, library.hidden, library.permission);
    library.handstand = TagId(transaction, testDb, "Handstand");
    library.progression = TagId(transaction, testDb, "Beginner Handstand Progression");
    library.secretTag = TagId(transaction, testDb, "Secret sequence");
    return library;
}

TEST(VideoLibraryQueryTest, ParsesTheStackAndNamesWhatIsWrong) {
    std::vector<StackLevel> levels;
    EXPECT_TRUE(ParseStack("", levels).Ok());
    EXPECT_TRUE(levels.empty());
    ASSERT_TRUE(ParseStack("instructor:3,4;category:1;tag:7;new;unwatched;saved", levels).Ok());
    ASSERT_EQ(levels.size(), 6u);
    EXPECT_EQ(levels[0].kind, LevelKind::Instructor);
    EXPECT_THAT(levels[0].ids, ElementsAre(3, 4));
    EXPECT_EQ(levels[1].kind, LevelKind::Category);
    EXPECT_EQ(levels[2].kind, LevelKind::Tag);
    EXPECT_EQ(levels[3].kind, LevelKind::NewVideos);
    EXPECT_EQ(levels[4].kind, LevelKind::NotWatched);
    EXPECT_TRUE(levels[4].ids.empty());
    EXPECT_EQ(levels[5].kind, LevelKind::Saved);
    EXPECT_TRUE(levels[5].ids.empty());

    // An unknown kind and an unknown ID each say which.
    EXPECT_THAT(ParseStack("teacher:3", levels).message, HasSubstr("\"teacher\""));
    EXPECT_THAT(ParseStack("teacher:3", levels).message, HasSubstr("new, unwatched or saved"));
    EXPECT_THAT(ParseStack("tag:seven", levels).message, HasSubstr("\"seven\""));
    EXPECT_FALSE(ParseStack("tag:0", levels).Ok());
    EXPECT_FALSE(ParseStack("tag:1,,2", levels).Ok());
    EXPECT_FALSE(ParseStack("tag:-1", levels).Ok());
    EXPECT_EQ(ParseStack("tag:1;", levels).field, "stack");

    std::vector<int64_t> open;
    ASSERT_TRUE(ParseOpenGroups("3;1", open).Ok());
    EXPECT_THAT(open, ElementsAre(3, 1));
    EXPECT_TRUE(ParseOpenGroups("", open).Ok());
    EXPECT_TRUE(open.empty());
    EXPECT_EQ(ParseOpenGroups("3;x", open).field, "open");

    EXPECT_TRUE(GroupingKindFromName("tag") == LevelKind::Tag);
    EXPECT_TRUE(GroupingKindFromName("instructor") == LevelKind::Instructor);
    EXPECT_TRUE(GroupingKindFromName("category") == LevelKind::Category);
    EXPECT_FALSE(GroupingKindFromName("new").has_value());
    EXPECT_FALSE(GroupingKindFromName("saved").has_value());
}

// Mason's example: Instructor (Jenn, PJ), then Category (Rope, Fabric), then a
// year and a month.
TEST(VideoLibraryQueryTest, MasonsExampleInstructorThenCategoryThenYearAndMonth) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LibraryMason", [&](Transaction& transaction) {
        const Library library = MakeLibrary(transaction, testDb);
        const VideoLibraryQuery query = QueryFor(testDb, Visitor());
        const std::vector<StackLevel> levels = {
            { LevelKind::Instructor, { library.jenn, library.pj } },
            { LevelKind::Category, { library.rope, library.fabric } },
        };

        // Jenn and PJ; the video they share is under each of them.
        LibraryGroups groups = query.Groups(transaction, Stack(levels));
        ASSERT_TRUE(groups.problem.Ok()) << groups.problem.message;
        EXPECT_EQ(groups.kind, "instructor");
        EXPECT_THAT(Described(groups.groups), ElementsAre("Jenn Bruyer:3", "PJ Perry:2"));

        // Each opens to Rope and Fabric.
        groups = query.Groups(transaction, Stack(levels, { library.jenn }));
        EXPECT_EQ(groups.kind, "category");
        EXPECT_THAT(Described(groups.groups), ElementsAre("Rope:2", "Fabric:1"));
        // PJ has no fabric video a visitor may watch: that group is left out.
        groups = query.Groups(transaction, Stack(levels, { library.pj }));
        EXPECT_THAT(Described(groups.groups), ElementsAre("Rope:2"));

        // And each of those offers a year, then a month, then a day.
        LibraryRequest request = Stack(levels, { library.pj, library.rope });
        groups = query.Groups(transaction, request);
        EXPECT_EQ(groups.kind, "year");
        EXPECT_THAT(Described(groups.groups), ElementsAre("2026:1", "2025:1"));
        request = Stack(levels, { library.jenn, library.rope });
        request.year = 2026;
        groups = query.Groups(transaction, request);
        EXPECT_EQ(groups.kind, "month");
        EXPECT_THAT(Described(groups.groups), ElementsAre("4:1", "3:1"));
        request.month = 3;
        groups = query.Groups(transaction, request);
        EXPECT_EQ(groups.kind, "day");
        EXPECT_THAT(Described(groups.groups), ElementsAre("10:1"));

        // The year and the month chosen: that group's videos.
        LibraryPage page = query.Videos(transaction, request, 1, 20);
        ASSERT_TRUE(page.problem.Ok()) << page.problem.message;
        EXPECT_THAT(Titles(page), ElementsAre("Jenn rope March"));
        EXPECT_EQ(page.total, 1);
        // With no date chosen, everything in the group, newest added first.
        page = query.Videos(transaction, Stack(levels, { library.jenn, library.rope }), 1, 20);
        EXPECT_THAT(Titles(page), ElementsAre("Both rope April", "Jenn rope March"));
        // With no group opened, everything the stack leaves, a page at a time.
        page = query.Videos(transaction, Stack(levels), 1, 3);
        EXPECT_EQ(page.total, 4);
        EXPECT_THAT(Titles(page),
            ElementsAre("Both rope April", "Jenn fabric March", "Jenn rope March"));
        page = query.Videos(transaction, Stack(levels), 2, 3);
        EXPECT_THAT(Titles(page), ElementsAre("PJ rope last year"));
        EXPECT_EQ(page.total, 4);
    });
}

// After the tag "Handstand", a second Tag filter offers "Beginner Handstand
// Progression" at once.
TEST(VideoLibraryQueryTest, ASecondTagLevelAfterHandstand) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LibrarySecondTag", [&](Transaction& transaction) {
        const Library library = MakeLibrary(transaction, testDb);
        const VideoLibraryQuery query = QueryFor(testDb, Visitor());
        const std::vector<StackLevel> handstand = { { LevelKind::Tag, { library.handstand } } };

        // Nothing typed: what the videos with Handstand also have, the most used
        // first, and never Handstand itself. Fewer than ten, so the page shows
        // them all.
        LibrarySuggestions suggestions =
            query.Suggestions(transaction, Stack(handstand), LevelKind::Tag, "", 20);
        ASSERT_TRUE(suggestions.problem.Ok()) << suggestions.problem.message;
        EXPECT_THAT(Described(suggestions.items),
            ElementsAre("Beginner Handstand Progression:2", "Rope basics:1"));
        EXPECT_EQ(suggestions.total, 2);

        // Two Tag levels ask for a tag from each.
        const std::vector<StackLevel> both = {
            { LevelKind::Tag, { library.handstand } },
            { LevelKind::Tag, { library.progression } },
        };
        const LibraryPage page = query.Videos(transaction, Stack(both), 1, 20);
        EXPECT_THAT(Titles(page), ElementsAre("Jenn fabric March", "Jenn rope March"));
        LibraryGroups groups = query.Groups(transaction, Stack(both));
        EXPECT_EQ(groups.kind, "tag");
        EXPECT_THAT(Described(groups.groups), ElementsAre("Handstand:2"));
        groups = query.Groups(transaction, Stack(both, { library.handstand }));
        EXPECT_THAT(Described(groups.groups), ElementsAre("Beginner Handstand Progression:2"));
        // A third offers nothing more: both of its tags are chosen already.
        suggestions = query.Suggestions(transaction, Stack(both), LevelKind::Tag, "", 20);
        EXPECT_THAT(suggestions.items, IsEmpty());
        EXPECT_EQ(suggestions.total, 0);
        // The other kinds are narrowed by the tags too.
        suggestions = query.Suggestions(transaction, Stack(both), LevelKind::Instructor, "", 20);
        EXPECT_THAT(Described(suggestions.items), ElementsAre("Jenn Bruyer:2"));
    });
}

// No group, count or suggestion tells a caller about a video they may not watch.
TEST(VideoLibraryQueryTest, NothingShowsOfAVideoTheCallerMayNotWatch) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LibraryAccess", [&](Transaction& transaction) {
        const Library library = MakeLibrary(transaction, testDb);
        const int64_t member = AddPerson(transaction, testDb, "library-member@example.com");
        const std::vector<StackLevel> everyone = {
            { LevelKind::Instructor, { library.jenn, library.pj } } };

        struct Caller {
            const char* who;
            VideosFilter filter;
        };
        const std::vector<Caller> withoutThePermission = {
            { "a signed-out visitor", Visitor() },
            { "a member without the permission", Member(member) },
        };
        for (const Caller& caller : withoutThePermission) {
            SCOPED_TRACE(caller.who);
            const VideoLibraryQuery query = QueryFor(testDb, caller.filter);
            // Counts: PJ's hidden video isn't in his.
            EXPECT_THAT(Described(query.Groups(transaction, Stack(everyone)).groups),
                ElementsAre("Jenn Bruyer:3", "PJ Perry:2"));
            // Dates: nothing was added on the hidden video's day.
            LibraryRequest april;
            april.year = 2026;
            april.month = 4;
            EXPECT_THAT(Described(query.Groups(transaction, april).groups), ElementsAre("1:1"));
            EXPECT_EQ(query.Videos(transaction, {}, 1, 20).total, 4);
            // Suggestions: its tag, its category and its only teacher aren't offered,
            // typed or not, and the totals don't count them.
            LibrarySuggestions tags = query.Suggestions(transaction, {}, LevelKind::Tag, "", 50);
            EXPECT_THAT(Described(tags.items), ElementsAre(
                "Handstand:3", "Beginner Handstand Progression:2", "Rope basics:1"));
            EXPECT_EQ(tags.total, 3);
            tags = query.Suggestions(transaction, {}, LevelKind::Tag, "Secret", 50);
            EXPECT_THAT(tags.items, IsEmpty());
            EXPECT_EQ(tags.total, 3);
            const LibrarySuggestions categories =
                query.Suggestions(transaction, {}, LevelKind::Category, "", 50);
            EXPECT_THAT(Described(categories.items), ElementsAre("Rope:3", "Fabric:1"));
            const LibrarySuggestions instructors =
                query.Suggestions(transaction, {}, LevelKind::Instructor, "", 50);
            EXPECT_THAT(Described(instructors.items), ElementsAre("Jenn Bruyer:3", "PJ Perry:2"));
            // Search doesn't find it by its title, tag, category or teacher.
            for (const char* words : { "Members", "Secret", "Hidden Teacher", "only flow" }) {
                LibraryRequest search;
                search.search = words;
                EXPECT_EQ(query.Videos(transaction, search, 1, 20).total, 0) << words;
            }
            // Choosing one of its IDs is answered as an ID that doesn't exist is.
            const LibraryGroups hiddenTag =
                query.Groups(transaction, Stack({ { LevelKind::Tag, { library.secretTag } } }));
            const LibraryGroups noSuchTag = query.Groups(
                transaction, Stack({ { LevelKind::Tag, { library.secretTag + 1000 } } }));
            EXPECT_EQ(hiddenTag.problem.message,
                "There is no tag " + std::to_string(library.secretTag) + ".");
            EXPECT_EQ(noSuchTag.problem.message,
                "There is no tag " + std::to_string(library.secretTag + 1000) + ".");
            EXPECT_THAT(hiddenTag.groups, IsEmpty());
            EXPECT_FALSE(query.Videos(transaction,
                Stack({ { LevelKind::Category, { library.hiddenCategory } } }), 1, 20).problem.Ok());
            EXPECT_FALSE(query.Suggestions(transaction,
                Stack({ { LevelKind::Instructor, { library.hiddenTeacher } } }),
                LevelKind::Tag, "", 20).problem.Ok());
        }

        // Someone who holds the permission sees all of it.
        const VideoLibraryQuery query = QueryFor(testDb, Member(member, { library.permission }));
        EXPECT_THAT(Described(query.Groups(transaction, Stack(everyone)).groups),
            ElementsAre("Jenn Bruyer:3", "PJ Perry:3"));
        EXPECT_EQ(query.Suggestions(transaction, {}, LevelKind::Tag, "secret", 50).items.size(), 1u);
        EXPECT_THAT(
            Described(query.Groups(
                transaction, Stack({ { LevelKind::Tag, { library.secretTag } } })).groups),
            ElementsAre("Secret sequence:1"));
    });
}

TEST(VideoLibraryQueryTest, NewVideosAndNotWatchedNarrowAndMakeNoGroups) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LibraryNew", [&](Transaction& transaction) {
        const int64_t owner = AddPerson(transaction, testDb, "new-owner@example.com");
        const int64_t member = AddPerson(transaction, testDb, "new-member@example.com");
        const int64_t fresh = AddVideo(transaction, testDb, owner, "Fresh");
        const int64_t started = AddVideo(transaction, testDb, owner, "Started");
        const int64_t old = AddVideo(transaction, testDb, owner, "Old");
        const auto addedDaysAgo = [&](int64_t video, const char* days) {
            transaction.RunSqlStatement(
                "UPDATE videos SET added_at = now_us() - $2::bigint * 86400000000 - 60000000 "
                "WHERE id = $1::bigint", std::to_string(video), days);
        };
        addedDaysAgo(fresh, "1");
        addedDaysAgo(started, "4");
        addedDaysAgo(old, "5");
        TableHelpers::VideoWatches watches(testDb.GetDatabaseHelper());
        watches.SaveProgress(transaction, member, fresh, 100, true);
        watches.SaveProgress(transaction, member, started, 100, false);

        const std::vector<StackLevel> fresher = { { LevelKind::NewVideos, {} } };
        const std::vector<StackLevel> unwatched = { { LevelKind::NotWatched, {} } };
        VideoLibraryQuery query = QueryFor(testDb, Member(member));
        // New is the last five days, the app's number.
        EXPECT_THAT(Titles(query.Videos(transaction, Stack(fresher), 1, 20)),
            ElementsAre("Fresh", "Started"));
        VideoLibrarySettings twoDays;
        twoDays.newVideoDays = 2;
        EXPECT_THAT(
            Titles(QueryFor(testDb, Member(member), twoDays).Videos(transaction, Stack(fresher), 1, 20)),
            ElementsAre("Fresh"));
        // Not watched leaves out what they finished; one only started still counts.
        EXPECT_THAT(Titles(query.Videos(transaction, Stack(unwatched), 1, 20)),
            ElementsAre("Started", "Old"));
        EXPECT_THAT(Titles(query.Videos(
            transaction, Stack({ fresher[0], unwatched[0] }), 1, 20)), ElementsAre("Started"));
        // Another person's watching, and a visitor's, change nothing.
        EXPECT_EQ(QueryFor(testDb, Member(owner)).Videos(transaction, Stack(unwatched), 1, 20).total, 3);
        EXPECT_EQ(QueryFor(testDb, Visitor()).Videos(transaction, Stack(unwatched), 1, 20).total, 3);

        // Neither makes a group: the stack goes straight to the date.
        const LibraryGroups groups = query.Groups(transaction, Stack({ fresher[0], unwatched[0] }));
        EXPECT_TRUE(groups.kind == "year") << groups.kind;
        ASSERT_EQ(groups.groups.size(), 1u);
        EXPECT_EQ(groups.groups[0].videoCount, 1);
        // And neither takes a choice or an opened group.
        EXPECT_FALSE(query.Groups(
            transaction, Stack({ { LevelKind::NewVideos, { 1 } } })).problem.Ok());
        EXPECT_EQ(query.Groups(transaction, Stack(fresher, { 1 })).problem.field, "open");
    });
}

TEST(VideoLibraryQueryTest, SavedKeepsOnlyWhatTheViewerSavedAndMayWatch) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LibrarySaved", [&](Transaction& transaction) {
        const Library library = MakeLibrary(transaction, testDb);
        const int64_t member = AddPerson(transaction, testDb, "saved-member@example.com");
        const int64_t other = AddPerson(transaction, testDb, "saved-other@example.com");
        const int64_t nothingSaved = AddPerson(transaction, testDb, "saved-nothing@example.com");
        TableHelpers::VideoSaves saves(testDb.GetDatabaseHelper());
        for (int64_t video : { library.jennRopeMarch, library.jennFabricMarch,
                 library.pjRopeLastYear, library.hidden }) {
            saves.Save(transaction, member, video);
        }
        saves.Save(transaction, other, library.bothRopeApril);
        saves.Save(transaction, other, library.jennRopeMarch);

        const StackLevel saved = { LevelKind::Saved, {} };
        const StackLevel teachers = { LevelKind::Instructor, { library.jenn, library.pj } };
        const VideoLibraryQuery query = QueryFor(testDb, Member(member));

        // Their own three: not the one only somebody else saved, nor the one
        // they saved and may not watch now.
        LibraryPage page = query.Videos(transaction, Stack({ saved }), 1, 20);
        ASSERT_TRUE(page.problem.Ok()) << page.problem.message;
        EXPECT_THAT(Titles(page),
            ElementsAre("Jenn fabric March", "Jenn rope March", "PJ rope last year"));
        EXPECT_EQ(page.total, 3);
        EXPECT_THAT(Titles(QueryFor(testDb, Member(other)).Videos(
            transaction, Stack({ saved }), 1, 20)),
            ElementsAre("Both rope April", "Jenn rope March"));
        EXPECT_EQ(QueryFor(testDb, Member(nothingSaved)).Videos(
            transaction, Stack({ saved }), 1, 20).total, 0);
        // With the permission, the fourth is there again.
        EXPECT_THAT(Titles(QueryFor(testDb, Member(member, { library.permission })).Videos(
            transaction, Stack({ saved }), 1, 20)),
            ElementsAre("Members only flow", "Jenn fabric March", "Jenn rope March",
                "PJ rope last year"));

        // With an instructor, a category and a tag, before them or after.
        EXPECT_THAT(Titles(query.Videos(transaction,
            Stack({ saved, { LevelKind::Instructor, { library.jenn } } }), 1, 20)),
            ElementsAre("Jenn fabric March", "Jenn rope March"));
        EXPECT_THAT(Titles(query.Videos(transaction,
            Stack({ { LevelKind::Category, { library.rope } }, saved }), 1, 20)),
            ElementsAre("Jenn rope March", "PJ rope last year"));
        EXPECT_THAT(Titles(query.Videos(transaction,
            Stack({ saved, { LevelKind::Tag, { library.progression } } }), 1, 20)),
            ElementsAre("Jenn fabric March", "Jenn rope March"));
        EXPECT_THAT(Titles(query.Videos(transaction,
            Stack({ { LevelKind::Instructor, { library.jenn } }, saved,
                { LevelKind::Category, { library.rope } },
                { LevelKind::Tag, { library.handstand } } }), 1, 20)),
            ElementsAre("Jenn rope March"));

        // The groups count only saved videos, and Saved is no group of its own.
        LibraryGroups groups = query.Groups(transaction, Stack({ saved, teachers }));
        ASSERT_TRUE(groups.problem.Ok()) << groups.problem.message;
        EXPECT_EQ(groups.kind, "instructor");
        EXPECT_THAT(Described(groups.groups), ElementsAre("Jenn Bruyer:2", "PJ Perry:1"));
        EXPECT_THAT(Described(query.Groups(transaction, Stack({ teachers })).groups),
            ElementsAre("Jenn Bruyer:3", "PJ Perry:2"));
        groups = query.Groups(transaction, Stack({ saved, teachers }, { library.jenn }));
        EXPECT_EQ(groups.kind, "year");
        EXPECT_THAT(Described(groups.groups), ElementsAre("2026:2"));
        EXPECT_THAT(Described(query.Groups(transaction, Stack({ saved })).groups),
            ElementsAre("2026:2", "2025:1"));
        // So do the choices offered for one more filter.
        EXPECT_THAT(Described(query.Suggestions(
            transaction, Stack({ saved }), LevelKind::Category, "", 20).items),
            ElementsAre("Rope:2", "Fabric:1"));

        // Taken out of their saved ones, it's gone from both.
        saves.Unsave(transaction, member, library.jennFabricMarch);
        EXPECT_THAT(Titles(query.Videos(transaction, Stack({ saved }), 1, 20)),
            ElementsAre("Jenn rope March", "PJ rope last year"));
        EXPECT_THAT(Described(query.Groups(transaction, Stack({ saved, teachers })).groups),
            ElementsAre("Jenn Bruyer:1", "PJ Perry:1"));

        // Signed out, it narrows nothing.
        EXPECT_EQ(QueryFor(testDb, Visitor()).Videos(
            transaction, Stack({ saved }), 1, 20).total, 4);

        // It takes no choices and no opened group.
        const LibraryProblem refused = query.Videos(transaction,
            Stack({ { LevelKind::Saved, { library.jennRopeMarch } } }), 1, 20).problem;
        EXPECT_EQ(refused.field, "stack");
        EXPECT_EQ(refused.message, "The saved filter takes no choices.");
        EXPECT_EQ(query.Groups(transaction, Stack({ saved }, { 1 })).problem.field, "open");
    });
}

TEST(VideoLibraryQueryTest, DatesAreInTheStudiosTimeZone) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LibraryDates", [&](Transaction& transaction) {
        const int64_t owner = AddPerson(transaction, testDb, "dates-owner@example.com");
        // Three in the morning in Greenwich on New Year's Day is still the old
        // year's last evening in Los Angeles.
        SetAddedAt(transaction, AddVideo(transaction, testDb, owner, "Midnight"),
            "2026-01-01 03:00:00+00");
        // One that was made ready without VideoService goes by when it was made.
        const int64_t byHand = AddVideo(transaction, testDb, owner, "By hand");
        transaction.RunSqlStatement(
            "UPDATE videos SET created_at = 1750000000000000 WHERE id = $1::bigint",
            std::to_string(byHand));

        const VideoLibraryQuery utc = QueryFor(testDb, Visitor());
        EXPECT_THAT(Described(utc.Groups(transaction, {}).groups), ElementsAre("2026:1", "2025:1"));
        VideoLibrarySettings pacific;
        pacific.timeZone = "America/Los_Angeles";
        const VideoLibraryQuery local = QueryFor(testDb, Visitor(), pacific);
        // With no filters, the whole library by date.
        LibraryGroups groups = local.Groups(transaction, {});
        EXPECT_EQ(groups.kind, "year");
        EXPECT_THAT(Described(groups.groups), ElementsAre("2025:2"));
        LibraryRequest request;
        request.year = 2025;
        EXPECT_THAT(Described(local.Groups(transaction, request).groups),
            ElementsAre("12:1", "6:1"));
        request.month = 12;
        EXPECT_THAT(Described(local.Groups(transaction, request).groups), ElementsAre("31:1"));
        request.day = 31;
        EXPECT_THAT(Titles(local.Videos(transaction, request, 1, 20)), ElementsAre("Midnight"));
        // A day is the last level: nothing is under it.
        EXPECT_EQ(local.Groups(transaction, request).problem.field, "day");
    });
}

TEST(VideoLibraryQueryTest, SearchMatchesEveryWordSomewhere) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LibrarySearch", [&](Transaction& transaction) {
        const Library library = MakeLibrary(transaction, testDb);
        const VideoLibraryQuery query = QueryFor(testDb, Visitor());
        transaction.RunSqlStatement(
            "UPDATE videos SET description = 'Slow and 100% steady' WHERE id = $1::bigint",
            std::to_string(library.bothRopeApril));
        const auto found = [&](const char* words, std::vector<StackLevel> levels = {}) {
            LibraryRequest request = Stack(std::move(levels));
            request.search = words;
            const LibraryPage page = query.Videos(transaction, request, 1, 20);
            EXPECT_TRUE(page.problem.Ok()) << page.problem.message;
            return Titles(page);
        };
        // The title, the description, a tag, the category, an instructor's name.
        EXPECT_THAT(found("fabric march"), ElementsAre("Jenn fabric March"));
        EXPECT_THAT(found("STEADY"), ElementsAre("Both rope April"));
        EXPECT_THAT(found("basics"), ElementsAre("PJ rope last year"));
        EXPECT_THAT(found("Fabric"), ElementsAre("Jenn fabric March"));
        EXPECT_THAT(found("perry"), ElementsAre("Both rope April", "PJ rope last year"));
        // Every word, each wherever it is: PJ's name and the Rope basics tag.
        EXPECT_THAT(found("perry basics"), ElementsAre("PJ rope last year"));
        EXPECT_THAT(found("perry fabric"), IsEmpty());
        // LIKE's own characters are only characters.
        EXPECT_THAT(found("100%"), ElementsAre("Both rope April"));
        EXPECT_THAT(found("_"), IsEmpty());
        // Together with the stack, and in the groups' counts too.
        EXPECT_THAT(found("rope", { { LevelKind::Instructor, { library.jenn } } }),
            ElementsAre("Both rope April", "Jenn rope March"));
        LibraryRequest request = Stack({ { LevelKind::Instructor, { library.jenn, library.pj } } });
        request.search = "basics";
        EXPECT_THAT(Described(query.Groups(transaction, request).groups), ElementsAre("PJ Perry:1"));
    });
}

TEST(VideoLibraryQueryTest, VideosComeInTheOrderOfTheLastTagThatKeepsOne) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LibraryOrder", [&](Transaction& transaction) {
        TableHelpers::VideoTags tags(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "order-owner@example.com");
        const auto add = [&](const char* title, std::vector<std::string> tagNames, const char* at) {
            const int64_t video = AddVideo(transaction, testDb, owner, title);
            FileVideo(transaction, testDb, video, {}, 0, tagNames);
            SetAddedAt(transaction, video, at);
            return video;
        };
        const int64_t one = add("One", { "Progression", "Loose" }, "2026-01-01 00:00:00+00");
        const int64_t two = add("Two", { "Progression", "Loose" }, "2026-01-02 00:00:00+00");
        const int64_t three = add("Three", { "Progression", "Loose" }, "2026-01-03 00:00:00+00");
        add("Unplaced older", { "Progression" }, "2026-01-04 00:00:00+00");
        add("Unplaced newer", { "Progression" }, "2026-01-05 00:00:00+00");
        const int64_t progression = TagId(transaction, testDb, "Progression");
        const int64_t loose = TagId(transaction, testDb, "Loose");
        tags.SaveOrder(transaction, progression, { two, three, one });
        const VideoLibraryQuery query = QueryFor(testDb, Visitor());

        // The set order, then the ones without a place, newest first.
        EXPECT_THAT(Titles(query.Videos(
                transaction, Stack({ { LevelKind::Tag, { progression } } }), 1, 20)),
            ElementsAre("Two", "Three", "One", "Unplaced newer", "Unplaced older"));
        // A tag that keeps no order: newest first.
        EXPECT_THAT(Titles(query.Videos(transaction, Stack({ { LevelKind::Tag, { loose } } }), 1, 20)),
            ElementsAre("Three", "Two", "One"));
        // The last Tag level that keeps one decides, whichever comes last.
        EXPECT_THAT(Titles(query.Videos(transaction,
                Stack({ { LevelKind::Tag, { progression } }, { LevelKind::Tag, { loose } } }), 1, 20)),
            ElementsAre("Two", "Three", "One"));
        tags.SaveOrder(transaction, loose, { one, two, three });
        EXPECT_THAT(Titles(query.Videos(transaction,
                Stack({ { LevelKind::Tag, { progression } }, { LevelKind::Tag, { loose } } }), 1, 20)),
            ElementsAre("One", "Two", "Three"));
        // Paging keeps to it.
        EXPECT_THAT(Titles(query.Videos(
                transaction, Stack({ { LevelKind::Tag, { progression } } }), 2, 2)),
            ElementsAre("One", "Unplaced newer"));
        // Videos added at the same moment: the highest ID first.
        transaction.RunSqlStatement("UPDATE videos SET added_at = 5");
        tags.SaveOrder(transaction, loose, {});
        EXPECT_THAT(Titles(query.Videos(transaction, Stack({ { LevelKind::Tag, { loose } } }), 1, 20)),
            ElementsAre("Three", "Two", "One"));
        EXPECT_THROW(query.Videos(transaction, {}, 0, 20), std::invalid_argument);
    });
}

TEST(VideoLibraryQueryTest, SuggestionsPutStartsOfWordsFirstThenTheMostUsed) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LibrarySuggest", [&](Transaction& transaction) {
        const int64_t owner = AddPerson(transaction, testDb, "suggest-owner@example.com");
        const auto add = [&](const char* title, std::vector<std::string> tagNames) {
            FileVideo(transaction, testDb, AddVideo(transaction, testDb, owner, title), {}, 0, tagNames);
        };
        add("A", { "Handstand", "Beginner Handstand", "Freestanding", "Rope" });
        add("B", { "Beginner Handstand", "Freestanding", "Rope" });
        add("C", { "Freestanding" });
        const VideoLibraryQuery query = QueryFor(testDb, Visitor());

        // Both names with "hand" have a word that starts with it: the more used first.
        LibrarySuggestions suggestions = query.Suggestions(transaction, {}, LevelKind::Tag, "hand", 20);
        EXPECT_THAT(Described(suggestions.items),
            ElementsAre("Beginner Handstand:2", "Handstand:1"));
        // A word that starts with what was typed comes before a name that only
        // holds it, however much more that one is used.
        suggestions = query.Suggestions(transaction, {}, LevelKind::Tag, "be", 20);
        EXPECT_THAT(Described(suggestions.items), ElementsAre("Beginner Handstand:2"));
        suggestions = query.Suggestions(transaction, {}, LevelKind::Tag, "r", 20);
        EXPECT_THAT(Described(suggestions.items),
            ElementsAre("Rope:2", "Freestanding:3", "Beginner Handstand:2"));
        // Anywhere in the name, whatever its capitals and the spaces around it.
        suggestions = query.Suggestions(transaction, {}, LevelKind::Tag, " STAND ", 20);
        EXPECT_THAT(Described(suggestions.items),
            ElementsAre("Freestanding:3", "Beginner Handstand:2", "Handstand:1"));
        // How many there are in all, whatever was typed and however few are sent.
        EXPECT_EQ(suggestions.total, 4);
        suggestions = query.Suggestions(transaction, {}, LevelKind::Tag, "", 2);
        EXPECT_THAT(Described(suggestions.items), ElementsAre("Freestanding:3", "Beginner Handstand:2"));
        EXPECT_EQ(suggestions.total, 4);
        suggestions = query.Suggestions(transaction, {}, LevelKind::Tag, "nothing like it", 20);
        EXPECT_THAT(suggestions.items, IsEmpty());
        EXPECT_EQ(suggestions.total, 4);

        EXPECT_EQ(query.Suggestions(transaction, {}, LevelKind::NewVideos, "", 20).problem.field, "kind");
        EXPECT_EQ(query.Suggestions(
            transaction, {}, LevelKind::Tag, std::string(101, 'a'), 20).problem.field, "text");
        EXPECT_TRUE(query.Suggestions(
            transaction, {}, LevelKind::Tag, std::string(100, 'a'), 20).problem.Ok());
    });
}

TEST(VideoLibraryQueryTest, LimitsAndUnknownThingsAreRefusedByName) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LibraryLimits", [&](Transaction& transaction) {
        const Library library = MakeLibrary(transaction, testDb);
        const VideoLibraryQuery query = QueryFor(testDb, Visitor());
        const StackLevel handstand{ LevelKind::Tag, { library.handstand } };
        const auto problem = [&](const LibraryRequest& request) {
            return query.Groups(transaction, request).problem;
        };

        // Six levels at most.
        EXPECT_TRUE(problem(Stack(std::vector<StackLevel>(6, handstand))).Ok());
        EXPECT_THAT(problem(Stack(std::vector<StackLevel>(7, handstand))).message, HasSubstr("6 filters"));
        // Twenty choices in a level, and at least one.
        StackLevel many{ LevelKind::Tag, std::vector<int64_t>(21, library.handstand) };
        EXPECT_THAT(problem(Stack({ many })).message, HasSubstr("20 choices"));
        many.ids.resize(20);
        EXPECT_TRUE(problem(Stack({ many })).Ok());
        EXPECT_THAT(problem(Stack({ { LevelKind::Category, {} } })).message,
            HasSubstr("at least one category"));
        // An unknown ID of each kind.
        EXPECT_EQ(problem(Stack({ { LevelKind::Instructor, { library.jenn, 999999 } } })).message,
            "There is no instructor 999999.");
        EXPECT_EQ(problem(Stack({ { LevelKind::Category, { 999999 } } })).message,
            "There is no category 999999.");
        EXPECT_EQ(problem(Stack({ { LevelKind::Tag, { 999999 } } })).message, "There is no tag 999999.");
        // A group opened that isn't a choice, and more opened than there are levels.
        EXPECT_EQ(problem(Stack({ handstand }, { library.progression })).field, "open");
        EXPECT_EQ(problem(Stack({ handstand }, { library.handstand, library.handstand })).field, "open");
        // Dates that aren't dates.
        LibraryRequest request;
        request.month = 3;
        EXPECT_EQ(problem(request).field, "month");
        request.year = 2026;
        request.month = 13;
        EXPECT_EQ(problem(request).field, "month");
        request.month = 2;
        request.day = 29;
        EXPECT_EQ(query.Videos(transaction, request, 1, 20).problem.field, "day");
        request.year = 2028;
        EXPECT_TRUE(query.Videos(transaction, request, 1, 20).problem.Ok());
        request.year = 12;
        EXPECT_EQ(problem(request).field, "year");
        request = {};
        request.year = 2026;
        request.day = 3;
        EXPECT_EQ(problem(request).field, "day");
        // A search of more than 100 characters.
        request = {};
        request.search = std::string(101, 'a');
        EXPECT_EQ(problem(request).field, "search");
        request.search = std::string(100, 'a');
        EXPECT_TRUE(problem(request).Ok());
        // Or with a line break, or bytes that aren't text.
        for (const std::string& bad : { std::string("two\nlines"), std::string("cut \xE2\x82 short") }) {
            request.search = bad;
            EXPECT_EQ(problem(request).field, "search") << bad;
            EXPECT_EQ(problem(request).message, "The search has a character that can't be used.") << bad;
            EXPECT_EQ(query.Videos(transaction, request, 1, 20).problem.field, "search") << bad;
            const LibrarySuggestions typed = query.Suggestions(transaction, {}, LevelKind::Tag, bad, 20);
            EXPECT_EQ(typed.problem.field, "text") << bad;
            EXPECT_EQ(typed.problem.message, "The text has a character that can't be used.") << bad;
            EXPECT_TRUE(typed.items.empty()) << bad;
        }
        const LibrarySuggestions longText =
            query.Suggestions(transaction, {}, LevelKind::Tag, std::string(101, 'a'), 20);
        EXPECT_EQ(longText.problem.field, "text");
        EXPECT_THAT(longText.problem.message, HasSubstr("100 characters"));
        // The parts of a date, each by its own words.
        request = {};
        request.day = 3;
        EXPECT_EQ(problem(request).message, "A day needs its month.");
        request = {};
        request.month = 3;
        EXPECT_EQ(problem(request).message, "A month needs its year.");
        request.year = 2026;
        request.month = 2;
        request.day = 30;
        EXPECT_EQ(problem(request).message, "That month has no such day.");
        // A day is the last group there is.
        request.day = 10;
        EXPECT_EQ(problem(request).message, "A day has no groups under it.");
        EXPECT_TRUE(query.Videos(transaction, request, 1, 20).problem.Ok());
        // A choice is an ID, so never zero or less.
        EXPECT_EQ(problem(Stack({ { LevelKind::Tag, { 0 } } })).message, "A choice is an ID.");
        EXPECT_EQ(problem(Stack({ { LevelKind::Tag, { -4 } } })).message, "A choice is an ID.");
        EXPECT_EQ(problem(Stack(std::vector<StackLevel>(7, handstand))).message,
            "A stack has 6 filters at most.");
        EXPECT_EQ(problem(Stack({ StackLevel{ LevelKind::Tag, std::vector<int64_t>(21, library.handstand) } })).message,
            "A filter has 20 choices at most.");
    });
}

// No query per group: a level's groups and their counts are one query, however
// many videos, tags and chosen groups there are.
TEST(VideoLibraryQueryTest, ALevelsGroupsAreOneQueryWithTwoThousandVideos) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("LibraryQueries", [&](Transaction& transaction) {
        const int64_t owner = AddPerson(transaction, testDb, "queries-owner@example.com");
        transaction.RunSqlStatement(
            "INSERT INTO videos (title, owner_person_id, status, visibility) "
            "SELECT 'Video ' || n, $1::bigint, 'ready', 'public' FROM generate_series(1, 2000) n",
            std::to_string(owner));
        transaction.RunSqlStatement(
            "INSERT INTO video_tags (name) SELECT 'Tag ' || n FROM generate_series(1, 200) n");
        transaction.RunSqlStatement(
            "INSERT INTO video_tag_assignments (video_id, tag_id) SELECT v.id, t.id "
            "FROM (SELECT id, row_number() OVER (ORDER BY id) AS n FROM videos) v "
            "JOIN (SELECT id, row_number() OVER (ORDER BY id) AS n FROM video_tags) t "
            "ON t.n IN (v.n % 200 + 1, (v.n * 7) % 200 + 1)");
        std::vector<int64_t> tagIds;
        for (const KeyValueTable& row : transaction.RunSqlStatementReturningKeyValueTableArray(
                 "SELECT id FROM video_tags ORDER BY id")) {
            tagIds.push_back(std::stoll(row.at("id")));
        }
        ASSERT_EQ(tagIds.size(), 200u);

        CountingTransaction counted(transaction);
        const VideoLibraryQuery query = QueryFor(testDb, Visitor());
        const auto groupsOf = [&](size_t chosen) {
            counted.ResetStatementCount();
            const LibraryGroups groups = query.Groups(counted, Stack({ { LevelKind::Tag,
                std::vector<int64_t>(tagIds.begin(), tagIds.begin() + chosen) } }));
            EXPECT_TRUE(groups.problem.Ok()) << groups.problem.message;
            EXPECT_EQ(groups.groups.size(), chosen);
            return groups;
        };
        // One query checks the chosen IDs and one answers, for one group or twenty.
        groupsOf(1);
        EXPECT_EQ(counted.GetStatementCount(), 2);
        const LibraryGroups twenty = groupsOf(20);
        EXPECT_EQ(counted.GetStatementCount(), 2);
        EXPECT_EQ(std::to_string(twenty.groups[0].videoCount),
            transaction.RunSqlStatementReturningOneValue(
                "SELECT count(*) FROM video_tag_assignments WHERE tag_id = $1::bigint",
                std::to_string(tagIds[0])));

        // Every tag's count for the suggestions is one query too.
        counted.ResetStatementCount();
        const LibrarySuggestions suggestions =
            query.Suggestions(counted, {}, LevelKind::Tag, "", 50);
        EXPECT_EQ(counted.GetStatementCount(), 1);
        EXPECT_EQ(suggestions.total, 200);
        EXPECT_EQ(suggestions.items.size(), 50u);
        // And a page of videos is the check, the total and the page.
        counted.ResetStatementCount();
        const LibraryPage page =
            query.Videos(counted, Stack({ { LevelKind::Tag, { tagIds[0], tagIds[1] } } }), 1, 20);
        EXPECT_EQ(counted.GetStatementCount(), 3);
        EXPECT_GT(page.total, 0);
    });
}

}  // namespace
}  // namespace Video
