#pragma once

#include <cstdint>
#include <string>
#include <string_view>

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

}  // namespace VideoTest
