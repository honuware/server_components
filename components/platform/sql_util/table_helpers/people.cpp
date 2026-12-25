#include "people.h"

#include "db_schema/auth_events.h"
#include "db_schema/device_tokens.h"
#include "db_schema/email_verifications.h"
#include "db_schema/password_reset_tokens.h"
#include "db_schema/people.h"
#include "db_schema/person_external_logins.h"
#include "sql_util/database_access/database_crud_helpers.h"
#include "sql_util/database_access/database_util.h"
#include "util/date_time_util.h"
#include "util/mail/mail_helper.h"
#include "util/types.h"

namespace TableHelpers {

std::string NormalizePersonEmail(std::string_view email) {
    return StringToLower(StringTrim(email));
}

std::string NoSignInEmail(int64_t personId) {
    return "no-sign-in-" + StringFromInt(personId) + "@" + std::string(kNoSignInEmailDomain);
}

bool IsNoSignInEmail(std::string_view email) {
    return NormalizePersonEmail(email).ends_with("@" + std::string(kNoSignInEmailDomain));
}

bool IsReservedEmailAddress(std::string_view email) {
    return ::Mail::IsUndeliverableAddress(NormalizePersonEmail(email));
}

bool IsSupportPersonEmail(std::string_view email) {
    return NormalizePersonEmail(email) == kSupportPersonEmail;
}

std::string NotSupportPersonSql(std::string_view emailColumn) {
    return std::string(emailColumn) + " <> '" + std::string(kSupportPersonEmail) + "'";
}

People::People(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {}

int64_t People::AddPerson(
    Transaction& transaction,
    std::string_view email,
    std::string_view firstName,
    std::string_view lastName,
    std::string_view passwordHash) {
    KeyValueTable kv = {
        { std::string(DbSchema::kPeopleEmail), NormalizePersonEmail(email) },
        { std::string(DbSchema::kPeopleFirstName), std::string(firstName) },
        { std::string(DbSchema::kPeopleLastName), std::string(lastName) },
        { std::string(DbSchema::kPeoplePasswordHash), std::string(passwordHash) }
    };
    return DbCrud::AddRowToTableFetchInt64PrimaryKey(
        transaction,
        databaseHelper_,
        DbSchema::kPeopleTable,
        kv);
}

// The address holds the id, which isn't known until the row is in, so the row
// goes in under a random one first. "!" is Deactivate's password hash: not a
// valid Argon2 hash string, so no password verifies against it.
int64_t People::AddPersonWithoutSignIn(
    Transaction& transaction,
    std::string_view firstName,
    std::string_view lastName) {
    const int64_t personId = std::stoll(transaction.RunSqlStatementReturningOneValue(
        "INSERT INTO people (email, first_name, last_name, password_hash, email_verified_at) "
        "VALUES ('no-sign-in-pending-' || replace(gen_random_uuid()::text, '-', '') || '@' || $1, "
        "$2, $3, '!', now_us()) RETURNING id",
        std::string(kNoSignInEmailDomain), std::string(firstName), std::string(lastName)));
    transaction.RunSqlStatement(
        "UPDATE people SET email = $2 WHERE id = $1",
        StringFromInt(personId), NoSignInEmail(personId));
    return personId;
}

int64_t People::EnsureSupportPerson(Transaction& transaction) {
    const std::string personId = transaction.RunSqlStatementReturningOneValue(
        "INSERT INTO people (email, first_name, last_name, password_hash, email_verified_at) "
        "VALUES ($1, $2, $3, '!', now_us()) ON CONFLICT (email) DO UPDATE SET "
        "first_name = EXCLUDED.first_name, last_name = EXCLUDED.last_name, password_hash = '!', "
        "email_verified_at = COALESCE(people.email_verified_at, now_us()), "
        "must_change_password = FALSE, failed_login_attempts = 0, locked_until = NULL "
        "RETURNING id",
        kSupportPersonEmail, kSupportPersonFirstName, kSupportPersonLastName);
    for (std::string_view table : {DbSchema::kDeviceTokensTable,
             DbSchema::kPersonExternalLoginsTable, DbSchema::kPasswordResetTokensTable,
             DbSchema::kEmailVerificationsTable}) {
        transaction.RunSqlStatement(
            "DELETE FROM " + std::string(table) + " WHERE person_id = $1::bigint", personId);
    }
    // Before the first visit any session is of whoever had the address until now.
    // After it they're other operators' visits, which go on.
    transaction.RunSqlStatement(
        "DELETE FROM sessions WHERE person_id = $1::bigint AND NOT EXISTS ("
        "SELECT 1 FROM auth_events WHERE person_id = $1::bigint AND kind = $2)",
        personId, DbSchema::kAuthEventsKindSupportSessionStarted);
    return std::stoll(personId);
}

bool People::IsSupportPerson(Transaction& transaction, int64_t personId) const {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT id FROM people WHERE id = $1::bigint AND email = $2",
        StringFromInt(personId), kSupportPersonEmail).empty();
}

KeyValueTableArray People::GetPeople(Transaction& transaction) const {
    KeyValueTableArray people = DbCrud::GetTableRows(
        transaction, databaseHelper_, DbSchema::kPeopleTable);
    std::erase_if(people, [](const KeyValueTable& person) {
        return IsSupportPersonEmail(person.at(std::string(DbSchema::kPeopleEmail)));
    });
    return people;
}

KeyValueTable People::GetPersonById(
    Transaction& transaction, int64_t personId) const {
    return DbCrud::GetRow(
        transaction,
        databaseHelper_,
        DbSchema::kPeopleTable,
        DbSchema::kPeopleId,
        StringFromInt(personId));
}

KeyValueTable People::LookupPersonByEmail(
    Transaction& transaction, std::string_view email) const {
    // CITEXT ignores capitals; spaces around a typed address are dropped here.
    return DbCrud::GetRow(
        transaction,
        databaseHelper_,
        DbSchema::kPeopleTable,
        DbSchema::kPeopleEmail,
        NormalizePersonEmail(email));
}

std::string People::GetCreatedAt(
    Transaction& transaction,
    int64_t personId) const {
    return transaction.RunSqlStatementReturningOneValue(
        "SELECT to_char(to_timestamp("
        + std::string(DbSchema::kPeopleCreatedAt)
        + " / 1000000.0), 'FMMonth FMDD, YYYY' ) AS friendly FROM "
        + std::string(DbSchema::kPeopleTable) + " WHERE "
        + std::string(DbSchema::kPeopleId) + " = $1",
        StringFromInt(personId));
}


void People::VerifyPersonEmail(
    Transaction& transaction, std::string_view email) {
    KeyValueTable person = LookupPersonByEmail(transaction, email);
    if (person.empty()) {
        throw std::runtime_error("People::VerifyPersonEmail - Person not found");
    }
    if(!person.at(std::string(DbSchema::kPeopleEmailVerifiedAt)).empty()) {
        throw std::runtime_error("People::VerifyPersonEmail - EmailVerifiedAt already set");
    }

    // Mark email as verified and (re)set the email to the given value.
    KeyValueTable kv = {
        {std::string(DbSchema::kPeopleUpdatedAt), std::string(DbSchema::kDatabaseInfoDefaultNow)},
        {std::string(DbSchema::kPeopleEmailVerifiedAt), std::string(DbSchema::kDatabaseInfoDefaultNow)}
    };
    DbCrud::UpdateRow(
        transaction,
        databaseHelper_,
        DbSchema::kPeopleTable,
        DbSchema::kPeopleEmail,
        NormalizePersonEmail(email),
        kv,
        { std::string(DbSchema::kDatabaseInfoDefaultNow) });
}

void People::UpdatePerson(
    Transaction& transaction,
    int64_t personId,
    const KeyValueTable& keyValueTable) {
    StringSet allowedFields = {
        std::string(DbSchema::kPeopleEmail),
        std::string(DbSchema::kPeopleFirstName),
        std::string(DbSchema::kPeopleLastName)
    };
    for (const auto& [key, value] : keyValueTable) {
        if (!SetContains(allowedFields, key)) {
            throw std::runtime_error("People::UpdatePerson - key not allowed");
        }
    }
    auto keyValueTableCopy = keyValueTable;
    auto emailIt = keyValueTableCopy.find(std::string(DbSchema::kPeopleEmail));
    if (emailIt != keyValueTableCopy.end()) {
        emailIt->second = NormalizePersonEmail(emailIt->second);
    }
    keyValueTableCopy[std::string(DbSchema::kPeopleUpdatedAt)] = DbSchema::kDatabaseInfoDefaultNow;
    // Update arbitrary fields for a person by id.
    DbCrud::UpdateRow(
        transaction,
        databaseHelper_,
        DbSchema::kPeopleTable,
        DbSchema::kPeopleId,
        StringFromInt(personId),
        keyValueTableCopy,
        { std::string(DbSchema::kDatabaseInfoDefaultNow) });
}

void People::UpdatePassword(
    Transaction& transaction,
    int64_t personId,
    std::string_view passwordHash) {
    KeyValueTable keyValueTable = {
        {std::string(DbSchema::kPeoplePasswordHash), std::string(passwordHash)},
        {std::string(DbSchema::kPeopleUpdatedAt), std::string(DbSchema::kDatabaseInfoDefaultNow)}
    };
    DbCrud::UpdateRow(
        transaction,
        databaseHelper_,
        DbSchema::kPeopleTable,
        DbSchema::kPeopleId,
        StringFromInt(personId),
        keyValueTable,
        { std::string(DbSchema::kDatabaseInfoDefaultNow) });
}

void People::SetMustChangePassword(
    Transaction& transaction,
    int64_t personId,
    bool mustChangePassword) {
    KeyValueTable keyValueTable = {
        {std::string(DbSchema::kPeopleMustChangePassword),
         mustChangePassword ? "true" : "false"},
        {std::string(DbSchema::kPeopleUpdatedAt),
         std::string(DbSchema::kDatabaseInfoDefaultNow)}
    };
    DbCrud::UpdateRow(
        transaction,
        databaseHelper_,
        DbSchema::kPeopleTable,
        DbSchema::kPeopleId,
        StringFromInt(personId),
        keyValueTable,
        { std::string(DbSchema::kDatabaseInfoDefaultNow), "true", "false" });
}

void People::ClearLoginLockout(Transaction& transaction, int64_t personId) {
    transaction.RunSqlStatement(
        "UPDATE people "
        "SET failed_login_attempts = 0, locked_until = NULL, updated_at = now_us() "
        "WHERE id = $1",
        StringFromInt(personId));
}

// "!" is not a valid Argon2 hash string, so no password verifies against it.
void People::Deactivate(
    Transaction& transaction,
    int64_t personId,
    std::string_view replacementEmail) {
    transaction.RunSqlStatement(
        "UPDATE people "
        "SET email = $2, password_hash = '!', email_verified_at = NULL, "
        "must_change_password = false, updated_at = now_us() "
        "WHERE id = $1",
        StringFromInt(personId), std::string(replacementEmail));
}

void People::DeletePerson(Transaction& transaction, int64_t personId) {
    DbCrud::DeleteRow(
        transaction,
        databaseHelper_,
        DbSchema::kPeopleTable,
        DbSchema::kPeopleId,
        StringFromInt(personId));
}

} // namespace TableHelpers

