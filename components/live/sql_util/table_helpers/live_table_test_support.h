#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "sql_util/database_access/transaction.h"
#include "test/src/util/database_test_helper.h"

// What the live tests share, straight through the table helpers.
namespace LiveTest {

inline constexpr int64_t kStart = 1800000000000000;  // January 2027

// Their first name is the email's part before the @, and their last name is Guest.
int64_t AddPerson(Transaction& transaction, TestDatabaseUtil& testDb, const std::string& email);

// A session broadcast as YouTube's 00123456789.
int64_t AddSession(
    Transaction& transaction, TestDatabaseUtil& testDb, const std::string& title,
    const std::string& status = "live", const std::string& visibility = "public");

// Somebody new in the session with this status, who agreed to everything.
int64_t AddParticipant(
    Transaction& transaction, TestDatabaseUtil& testDb, int64_t sessionId, int64_t personId,
    const std::string& status);

std::string StatusOf(Transaction& transaction, int64_t participantId);

int64_t CountRows(Transaction& transaction, const std::string& table);

// Whether the database refuses the statement. In a savepoint, so the test's
// transaction can go on.
bool IsRefused(Transaction& transaction, const std::string& sql);

}  // namespace LiveTest
