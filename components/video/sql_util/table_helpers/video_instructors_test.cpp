#include "sql_util/table_helpers/video_instructors.h"

#include <string>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/person_merge/person_merge_helper.h"
#include "business_logic/person_merge/person_merge_rules.h"
#include "sql_util/table_helpers/video_table_test_support.h"
#include "sql_util/table_helpers/video_tags.h"
#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

using ::testing::ElementsAre;
using VideoTest::AddPerson;
using VideoTest::AddVideo;

int64_t AddNamedPerson(
    Transaction& transaction, TestDatabaseUtil& testDb, const std::string& email,
    const std::string& first, const std::string& last) {
    return testDb.AddPerson(transaction, email, first, last, "hash");
}

TEST(VideoInstructorsTableTest, ReplaceKeepsTheOrderAndCountsAPersonOnce) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoInstructorsReplace", [&](Transaction& transaction) {
        VideoInstructors instructors(testDb.GetDatabaseHelper());
        const int64_t jenn = AddNamedPerson(transaction, testDb, "jenn@example.com", "Jenn", "Bruyer");
        const int64_t pj = AddNamedPerson(transaction, testDb, "pj@example.com", "PJ", "Perry");
        const int64_t video = AddVideo(transaction, testDb, jenn, "Duo");

        instructors.Replace(transaction, video, { pj, jenn, pj });
        EXPECT_THAT(instructors.ListPersonIds(transaction, video), ElementsAre(pj, jenn));
        instructors.Replace(transaction, video, { jenn });
        EXPECT_THAT(instructors.ListPersonIds(transaction, video), ElementsAre(jenn));
        EXPECT_TRUE(instructors.IsInstructor(transaction, video, jenn));
        EXPECT_FALSE(instructors.IsInstructor(transaction, video, pj));
        instructors.Replace(transaction, video, {});
        EXPECT_TRUE(instructors.ListPersonIds(transaction, video).empty());
    });
}

TEST(VideoInstructorsTableTest, ListGivesNamesAndNothingElse) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoInstructorsList", [&](Transaction& transaction) {
        VideoInstructors instructors(testDb.GetDatabaseHelper());
        const int64_t jenn = AddNamedPerson(transaction, testDb, "jenn@example.com", "Jenn", "Bruyer");
        const int64_t pj = AddNamedPerson(transaction, testDb, "pj@example.com", "PJ", "Perry");
        const int64_t first = AddVideo(transaction, testDb, jenn, "First");
        const int64_t second = AddVideo(transaction, testDb, jenn, "Second");
        instructors.Replace(transaction, first, { jenn, pj });
        instructors.Replace(transaction, second, { pj });

        const KeyValueTableArray rows = instructors.ListForVideos(transaction, { first, second });
        ASSERT_EQ(rows.size(), 3u);
        EXPECT_EQ(rows[0].at("name"), "Jenn Bruyer");
        EXPECT_EQ(rows[1].at("name"), "PJ Perry");
        EXPECT_EQ(rows[2].at("video_id"), std::to_string(second));
        for (const KeyValueTable& row : rows) {
            EXPECT_EQ(row.size(), 3u);
            EXPECT_EQ(row.count("email"), 0u);
        }
        EXPECT_TRUE(instructors.ListForVideos(transaction, {}).empty());
    });
}

TEST(VideoInstructorsTableTest, WhatAPersonTeaches) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoInstructorsTeaches", [&](Transaction& transaction) {
        VideoInstructors instructors(testDb.GetDatabaseHelper());
        VideoTags tags(testDb.GetDatabaseHelper());
        const int64_t jenn = AddPerson(transaction, testDb, "teaches-jenn@example.com");
        const int64_t pj = AddPerson(transaction, testDb, "teaches-pj@example.com");
        const int64_t video = AddVideo(transaction, testDb, jenn, "Taught");
        const int64_t other = AddVideo(transaction, testDb, jenn, "Not taught");
        const int64_t handstand = tags.FindOrCreate(transaction, "Handstand");
        const int64_t rope = tags.FindOrCreate(transaction, "Rope");
        tags.ReplaceForVideo(transaction, video, { handstand });
        tags.ReplaceForVideo(transaction, other, { rope });
        instructors.Replace(transaction, video, { jenn });

        EXPECT_TRUE(instructors.TeachesAny(transaction, jenn));
        EXPECT_FALSE(instructors.TeachesAny(transaction, pj));
        EXPECT_TRUE(instructors.TeachesVideoWithTag(transaction, jenn, handstand));
        EXPECT_FALSE(instructors.TeachesVideoWithTag(transaction, jenn, rope));
        EXPECT_FALSE(instructors.TeachesVideoWithTag(transaction, pj, handstand));
    });
}

// The framework's own rule for a table that points at a person: the rows move
// to the account that's kept, and where both had the row, one is left.
TEST(VideoInstructorsTableTest, MergingTwoAccountsLeavesOneRowForAVideo) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoInstructorsMerge", [&](Transaction& transaction) {
        VideoInstructors instructors(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "merge-owner@example.com");
        const int64_t kept = AddPerson(transaction, testDb, "merge-kept@example.com");
        const int64_t duplicate = AddPerson(transaction, testDb, "merge-duplicate@example.com");
        const int64_t both = AddVideo(transaction, testDb, owner, "Both");
        const int64_t onlyDuplicate = AddVideo(transaction, testDb, owner, "Only the duplicate");
        instructors.Replace(transaction, both, { kept, duplicate });
        instructors.Replace(transaction, onlyDuplicate, { duplicate });

        PersonMerge::PersonMergeHelper merger(
            testDb.GetDatabaseHelper(), PersonMerge::PersonMergeRules::Framework());
        ASSERT_TRUE(merger.Merge(transaction, kept, duplicate, std::nullopt).Ok());

        EXPECT_THAT(instructors.ListPersonIds(transaction, both), ElementsAre(kept));
        EXPECT_THAT(instructors.ListPersonIds(transaction, onlyDuplicate), ElementsAre(kept));
    });
}

TEST(VideoInstructorsTableTest, DeletingAPersonOrAVideoTakesTheRows) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoInstructorsDelete", [&](Transaction& transaction) {
        VideoInstructors instructors(testDb.GetDatabaseHelper());
        const int64_t owner = AddPerson(transaction, testDb, "delete-owner@example.com");
        const int64_t teacher = AddPerson(transaction, testDb, "delete-teacher@example.com");
        const int64_t video = AddVideo(transaction, testDb, owner, "Kept");
        const int64_t gone = AddVideo(transaction, testDb, owner, "Gone");
        instructors.Replace(transaction, video, { teacher, owner });
        instructors.Replace(transaction, gone, { owner });

        transaction.RunSqlStatement("DELETE FROM people WHERE id = $1::bigint", std::to_string(teacher));
        EXPECT_THAT(instructors.ListPersonIds(transaction, video), ElementsAre(owner));
        transaction.RunSqlStatement("DELETE FROM videos WHERE id = $1::bigint", std::to_string(gone));
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
            "SELECT count(*) FROM video_instructors"), "1");
    });
}

}  // namespace
}  // namespace TableHelpers
