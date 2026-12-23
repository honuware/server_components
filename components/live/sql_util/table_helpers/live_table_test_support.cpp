#include "sql_util/table_helpers/live_table_test_support.h"

#include <exception>

#include "sql_util/table_helpers/live_participants.h"
#include "sql_util/table_helpers/live_sessions.h"
#include "sql_util/table_helpers/people.h"

namespace LiveTest {

int64_t AddPerson(Transaction& transaction, TestDatabaseUtil& testDb, const std::string& email) {
    return TableHelpers::People(testDb.GetDatabaseHelper())
        .AddPerson(transaction, email, email.substr(0, email.find('@')), "Guest", "hash");
}

int64_t AddSession(
    Transaction& transaction, TestDatabaseUtil& testDb, const std::string& title,
    const std::string& status, const std::string& visibility) {
    return TableHelpers::LiveSessions(testDb.GetDatabaseHelper()).AddSession(transaction, {
        { "title", title },
        { "scheduled_start_at", std::to_string(kStart) },
        { "status", status },
        { "provider", "youtube" },
        { "broadcast_id", "00123456789" },
        { "visibility", visibility },
    });
}

int64_t AddParticipant(
    Transaction& transaction, TestDatabaseUtil& testDb, int64_t sessionId, int64_t personId,
    const std::string& status) {
    KeyValueTable row = {
        { "live_session_id", std::to_string(sessionId) },
        { "person_id", std::to_string(personId) },
        { "status", status },
        { "agreed_to_recording", "true" },
        { "agreed_to_being_shown", "true" },
        { "confirmed_adult", "true" },
        { "consented_at", std::to_string(kStart) },
        { "consent_version", "test" },
    };
    if (status == "requested" || status == "invited" || status == "on_stage") {
        row["is_open"] = "true";
    }
    return TableHelpers::LiveParticipants(testDb.GetDatabaseHelper()).AddParticipant(transaction, row);
}

std::string StatusOf(Transaction& transaction, int64_t participantId) {
    return transaction.RunSqlStatementReturningOneValue(
        "SELECT status FROM live_participants WHERE id = $1::bigint", std::to_string(participantId));
}

int64_t CountRows(Transaction& transaction, const std::string& table) {
    return std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT count(*) FROM " + table));
}

bool IsRefused(Transaction& transaction, const std::string& sql) {
    transaction.RunSqlStatement("SAVEPOINT live_refusal");
    bool refused = false;
    try {
        transaction.RunSqlStatement(sql);
    } catch (const std::exception&) {
        refused = true;
    }
    transaction.RunSqlStatement("ROLLBACK TO SAVEPOINT live_refusal");
    return refused;
}

}  // namespace LiveTest
