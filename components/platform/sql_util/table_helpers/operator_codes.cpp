#include "operator_codes.h"

#include <sstream>

#include "util/types.h"

namespace TableHelpers {
namespace {

constexpr std::string_view kSelect =
    "SELECT person_id, secret, confirmed_us, last_used_step, recovery_code_hashes, "
    "failed_checks, locked_until_us FROM operator_codes WHERE person_id = $1::bigint";

std::optional<int64_t> OptionalNumber(const std::string& value) {
    return value.empty() ? std::nullopt : std::optional<int64_t>(std::stoll(value));
}

std::optional<OperatorCodeRow> ReadRow(
    Transaction& transaction, std::string_view sql, int64_t personId) {
    const KeyValueTableArray rows =
        transaction.RunSqlStatementReturningKeyValueTableArray(sql, StringFromInt(personId));
    if (rows.empty()) return std::nullopt;
    const KeyValueTable& values = rows.front();
    OperatorCodeRow row;
    row.personId = personId;
    row.secret = values.at("secret");
    row.confirmedUs = OptionalNumber(values.at("confirmed_us"));
    row.lastUsedStep = std::stoll(values.at("last_used_step"));
    std::istringstream hashes(values.at("recovery_code_hashes"));
    for (std::string hash; hashes >> hash;) row.recoveryCodeHashes.push_back(hash);
    row.failedChecks = std::stoll(values.at("failed_checks"));
    row.lockedUntilUs = OptionalNumber(values.at("locked_until_us"));
    return row;
}

// For NULLIF($n, '')::bigint.
std::string OrEmpty(const std::optional<int64_t>& value) {
    return value ? StringFromInt(*value) : "";
}

}  // namespace

std::optional<OperatorCodeRow> OperatorCodes::Lookup(
    Transaction& transaction, int64_t personId) const {
    return ReadRow(transaction, kSelect, personId);
}

std::optional<OperatorCodeRow> OperatorCodes::LookupForUpdate(
    Transaction& transaction, int64_t personId) const {
    return ReadRow(transaction, std::string(kSelect) + " FOR UPDATE", personId);
}

bool OperatorCodes::SetUnconfirmedSecret(
    Transaction& transaction, int64_t personId, std::string_view encryptedSecret) {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
        "INSERT INTO operator_codes (person_id, secret) VALUES ($1::bigint, $2) "
        "ON CONFLICT (person_id) DO UPDATE SET secret = EXCLUDED.secret, last_used_step = 0 "
        "WHERE operator_codes.confirmed_us IS NULL RETURNING id",
        StringFromInt(personId), encryptedSecret).empty();
}

void OperatorCodes::Save(Transaction& transaction, const OperatorCodeRow& row) {
    std::string hashes;
    for (const std::string& hash : row.recoveryCodeHashes) {
        hashes += (hashes.empty() ? "" : " ") + hash;
    }
    transaction.RunSqlStatement(
        "UPDATE operator_codes SET confirmed_us = NULLIF($2::text, '')::bigint, "
        "last_used_step = $3::bigint, recovery_code_hashes = $4, failed_checks = $5::bigint, "
        "locked_until_us = NULLIF($6::text, '')::bigint WHERE person_id = $1::bigint",
        StringFromInt(row.personId), OrEmpty(row.confirmedUs), StringFromInt(row.lastUsedStep),
        hashes, StringFromInt(row.failedChecks), OrEmpty(row.lockedUntilUs));
}

bool OperatorCodes::Delete(Transaction& transaction, int64_t personId) {
    transaction.RunSqlStatement(
        "DELETE FROM operator_sessions WHERE person_id = $1::bigint", StringFromInt(personId));
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
        "DELETE FROM operator_codes WHERE person_id = $1::bigint RETURNING id",
        StringFromInt(personId)).empty();
}

void OperatorCodes::OpenSession(Transaction& transaction, std::string_view sessionHash,
    int64_t personId, int64_t expiresUs) {
    transaction.RunSqlStatement("DELETE FROM operator_sessions WHERE expires_us <= now_us()");
    transaction.RunSqlStatement(
        "INSERT INTO operator_sessions (session_hash, person_id, expires_us) "
        "VALUES ($1, $2::bigint, $3::bigint) ON CONFLICT (session_hash) DO UPDATE SET "
        "person_id = EXCLUDED.person_id, opened_us = now_us(), expires_us = EXCLUDED.expires_us",
        sessionHash, StringFromInt(personId), StringFromInt(expiresUs));
}

std::optional<int64_t> OperatorCodes::SessionOpenUntil(
    Transaction& transaction, std::string_view sessionHash, int64_t personId) const {
    const KeyValueTableArray rows = transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT s.expires_us FROM operator_sessions s "
        "JOIN operator_codes c ON c.person_id = s.person_id AND c.confirmed_us IS NOT NULL "
        "WHERE s.session_hash = $1 AND s.person_id = $2::bigint AND s.expires_us > now_us()",
        sessionHash, StringFromInt(personId));
    if (rows.empty()) return std::nullopt;
    return std::stoll(rows.front().at("expires_us"));
}

}  // namespace TableHelpers
