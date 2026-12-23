#include "sql_util/table_helpers/video_share_links.h"

#include <string>

#include "db_schema/video_share_links.h"
#include "sql_util/database_access/database_crud_helpers.h"
#include "util/types.h"

namespace TableHelpers {

namespace {

// Every column but token_hash.
constexpr std::string_view kSelectLink =
    "SELECT id, video_id, expires_at, revoked_at, created_by_person_id, created_at "
    "FROM video_share_links ";

KeyValueTable FirstOrEmpty(const KeyValueTableArray& rows) {
    return rows.empty() ? KeyValueTable() : rows[0];
}

}  // namespace

VideoShareLinks::VideoShareLinks(DatabaseHelper databaseHelper) : databaseHelper_(databaseHelper) {}

int64_t VideoShareLinks::AddLink(
    Transaction& transaction,
    int64_t videoId,
    std::string_view tokenHash,
    std::optional<int64_t> expiresAtUs,
    int64_t createdByPersonId) {
    KeyValueTable row = {
        { std::string(DbSchema::kVideoShareLinksVideoId), StringFromInt(videoId) },
        { std::string(DbSchema::kVideoShareLinksTokenHash), std::string(tokenHash) },
        { std::string(DbSchema::kVideoShareLinksCreatedByPersonId), StringFromInt(createdByPersonId) },
    };
    if (expiresAtUs.has_value()) {
        row[std::string(DbSchema::kVideoShareLinksExpiresAt)] = StringFromInt(*expiresAtUs);
    }
    return DbCrud::AddRowToTableFetchInt64PrimaryKey(
        transaction, databaseHelper_, DbSchema::kVideoShareLinksTable, row);
}

KeyValueTable VideoShareLinks::GetLink(Transaction& transaction, int64_t linkId) const {
    return FirstOrEmpty(transaction.RunSqlStatementReturningKeyValueTableArray(
        std::string(kSelectLink) + "WHERE id = $1::bigint", StringFromInt(linkId)));
}

KeyValueTable VideoShareLinks::FindByHash(
    Transaction& transaction, std::string_view tokenHash) const {
    return FirstOrEmpty(transaction.RunSqlStatementReturningKeyValueTableArray(
        std::string(kSelectLink) + "WHERE token_hash = $1", std::string(tokenHash)));
}

KeyValueTableArray VideoShareLinks::ListForVideo(Transaction& transaction, int64_t videoId) const {
    return transaction.RunSqlStatementReturningKeyValueTableArray(
        std::string(kSelectLink) + "WHERE video_id = $1::bigint ORDER BY created_at DESC, id DESC",
        StringFromInt(videoId));
}

bool VideoShareLinks::SetExpiresAt(
    Transaction& transaction, int64_t linkId, std::optional<int64_t> expiresAtUs) {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
        "UPDATE video_share_links SET expires_at = NULLIF($2, '')::bigint "
        "WHERE id = $1::bigint RETURNING id",
        StringFromInt(linkId),
        expiresAtUs.has_value() ? StringFromInt(*expiresAtUs) : std::string()).empty();
}

bool VideoShareLinks::Revoke(Transaction& transaction, int64_t linkId) {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
        "UPDATE video_share_links SET revoked_at = COALESCE(revoked_at, now_us()) "
        "WHERE id = $1::bigint RETURNING id",
        StringFromInt(linkId)).empty();
}

bool VideoShareLinks::DeleteLink(Transaction& transaction, int64_t linkId) {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
        "DELETE FROM video_share_links WHERE id = $1::bigint RETURNING id",
        StringFromInt(linkId)).empty();
}

}  // namespace TableHelpers
