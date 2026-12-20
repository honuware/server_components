#include "sql_util/table_helpers/external_login_codes.h"

#include "db_schema/external_login_codes.h"
#include "sql_util/database_access/database_crud_helpers.h"

namespace TableHelpers {

namespace {

constexpr int64_t kDayUs = 24LL * 60LL * 60LL * 1000000LL;

}  // namespace

ExternalLoginCodes::ExternalLoginCodes(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {}

int64_t ExternalLoginCodes::AddCode(
    Transaction& transaction,
    std::string_view codeHash,
    const ExternalLoginCodeIdentity& identity,
    std::string_view siteKey,
    int64_t expiresUs) {
    transaction.RunSqlStatement(
        "DELETE FROM external_login_codes WHERE expires_us < now_us() - $1::bigint",
        StringFromInt(kDayUs));
    KeyValueTable row = {
        { std::string(DbSchema::kExternalLoginCodesCodeHash), std::string(codeHash) },
        { std::string(DbSchema::kExternalLoginCodesProvider), identity.provider },
        { std::string(DbSchema::kExternalLoginCodesSubject), identity.subject },
        { std::string(DbSchema::kExternalLoginCodesEmail), identity.email },
        { std::string(DbSchema::kExternalLoginCodesEmailVerified),
          identity.emailVerified ? "true" : "false" },
        { std::string(DbSchema::kExternalLoginCodesFirstName), identity.firstName },
        { std::string(DbSchema::kExternalLoginCodesLastName), identity.lastName },
        { std::string(DbSchema::kExternalLoginCodesSiteKey), std::string(siteKey) },
        { std::string(DbSchema::kExternalLoginCodesExpiresUs), StringFromInt(expiresUs) }
    };
    return DbCrud::AddRowToTableFetchInt64PrimaryKey(
        transaction,
        databaseHelper_,
        DbSchema::kExternalLoginCodesTable,
        row);
}

KeyValueTable ExternalLoginCodes::FindLive(
    Transaction& transaction,
    std::string_view codeHash,
    std::string_view siteKey) const {
    KeyValueTableArray rows = transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT id, code_hash, provider, subject, email, email_verified, "
        "first_name, last_name, site_key, expires_us, used_us, created_us "
        "FROM external_login_codes "
        "WHERE code_hash = $1 AND site_key = $2 "
        "AND used_us IS NULL AND expires_us > now_us()",
        std::string(codeHash),
        std::string(siteKey));
    if (rows.empty()) {
        return {};
    }
    return rows[0];
}

bool ExternalLoginCodes::Consume(Transaction& transaction, int64_t codeId) {
    KeyValueTableArray used = transaction.RunSqlStatementReturningKeyValueTableArray(
        "UPDATE external_login_codes SET used_us = now_us() "
        "WHERE id = $1 AND used_us IS NULL AND expires_us > now_us() "
        "RETURNING id",
        StringFromInt(codeId));
    return !used.empty();
}

}  // namespace TableHelpers
