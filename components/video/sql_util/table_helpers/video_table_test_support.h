#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "test/src/util/database_test_helper.h"

// Rows the video component's tests share.
namespace VideoTest {

int64_t AddPerson(Transaction& transaction, TestDatabaseUtil& testDb, std::string_view email);

int64_t AddPermission(Transaction& transaction, TestDatabaseUtil& testDb, std::string_view name);

// A video by title, straight through the table helper.
int64_t AddVideo(
    Transaction& transaction, TestDatabaseUtil& testDb, int64_t ownerPersonId,
    std::string_view title,
    std::string_view status = "ready", std::string_view visibility = "public");

// Gives the video a poster, a tiny picture, and returns its source photo's ID.
int64_t AddPoster(Transaction& transaction, TestDatabaseUtil& testDb, int64_t videoId);

std::string Column(const KeyValueTable& row, std::string_view column);

// Somebody with a name, for a test that reads instructors' names.
int64_t AddNamedPerson(
    Transaction& transaction, TestDatabaseUtil& testDb, std::string_view email,
    std::string_view firstName, std::string_view lastName);

int64_t AddCategory(Transaction& transaction, TestDatabaseUtil& testDb, std::string_view name);

// The tag's ID, made when there is none.
int64_t TagId(Transaction& transaction, TestDatabaseUtil& testDb, std::string_view name);

// Files the video: its instructors, its category (0 for none) and its tags, by
// name. What it had before is replaced.
void FileVideo(
    Transaction& transaction, TestDatabaseUtil& testDb, int64_t videoId,
    const std::vector<int64_t>& instructorPersonIds, int64_t categoryId,
    const std::vector<std::string>& tagNames);

// Says when the video went on the site, as "2026-03-10 12:00:00+00".
void SetAddedAt(Transaction& transaction, int64_t videoId, std::string_view when);

// Opens the video only to holders of the permission.
void LimitToPermission(
    Transaction& transaction, TestDatabaseUtil& testDb, int64_t videoId, int64_t permissionId);

}  // namespace VideoTest
