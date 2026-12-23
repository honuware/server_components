#include "sql_util/table_helpers/person_external_logins.h"

#include "db_schema/person_external_logins.h"
#include "sql_util/database_access/database_crud_helpers.h"

namespace TableHelpers {

PersonExternalLogins::PersonExternalLogins(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {}

int64_t PersonExternalLogins::AddLink(
    Transaction& transaction,
    int64_t personId,
    std::string_view provider,
    std::string_view subject,
    std::string_view email) {
    KeyValueTable row = {
        { std::string(DbSchema::kPersonExternalLoginsPersonId), StringFromInt(personId) },
        { std::string(DbSchema::kPersonExternalLoginsProvider), std::string(provider) },
        { std::string(DbSchema::kPersonExternalLoginsSubject), std::string(subject) },
        { std::string(DbSchema::kPersonExternalLoginsEmail), std::string(email) }
    };
    return DbCrud::AddRowToTableFetchInt64PrimaryKey(
        transaction,
        databaseHelper_,
        DbSchema::kPersonExternalLoginsTable,
        row);
}

KeyValueTable PersonExternalLogins::FindBySubject(
    Transaction& transaction,
    std::string_view provider,
    std::string_view subject) const {
    KeyValueTableArray rows = transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT id, person_id, provider, subject, email, linked_us, last_used_us "
        "FROM person_external_logins WHERE provider = $1 AND subject = $2",
        std::string(provider),
        std::string(subject));
    if (rows.empty()) {
        return {};
    }
    return rows[0];
}

KeyValueTableArray PersonExternalLogins::ListForPerson(
    Transaction& transaction,
    int64_t personId) const {
    return transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT id, person_id, provider, subject, email, linked_us, last_used_us "
        "FROM person_external_logins WHERE person_id = $1 ORDER BY id",
        StringFromInt(personId));
}

int64_t PersonExternalLogins::CountForPerson(
    Transaction& transaction, int64_t personId) const {
    return std::stoll(transaction.RunSqlStatementReturningOneValue(
        "SELECT count(*) FROM person_external_logins WHERE person_id = $1",
        StringFromInt(personId)));
}

void PersonExternalLogins::RecordUse(
    Transaction& transaction,
    int64_t linkId,
    std::string_view email) {
    transaction.RunSqlStatement(
        "UPDATE person_external_logins SET last_used_us = now_us(), email = $2 "
        "WHERE id = $1",
        StringFromInt(linkId),
        std::string(email));
}

bool PersonExternalLogins::RemoveForPerson(
    Transaction& transaction,
    int64_t personId,
    int64_t linkId) {
    KeyValueTableArray removed = transaction.RunSqlStatementReturningKeyValueTableArray(
        "DELETE FROM person_external_logins WHERE id = $1 AND person_id = $2 "
        "RETURNING id",
        StringFromInt(linkId),
        StringFromInt(personId));
    return !removed.empty();
}

int64_t PersonExternalLogins::RemoveAllForPerson(
    Transaction& transaction, int64_t personId) {
    KeyValueTableArray removed = transaction.RunSqlStatementReturningKeyValueTableArray(
        "DELETE FROM person_external_logins WHERE person_id = $1 RETURNING id",
        StringFromInt(personId));
    return static_cast<int64_t>(removed.size());
}

}  // namespace TableHelpers
