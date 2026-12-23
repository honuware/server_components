#include "platform_requests.h"

#include "db_schema/platform_requests.h"
#include "sql_util/database_access/database_crud_helpers.h"
#include "util/types.h"

namespace TableHelpers {

namespace {

constexpr std::string_view kSqlGetRequests =
    "SELECT * FROM platform_requests WHERE ($1::bigint = 0 OR id < $1::bigint) "
    "ORDER BY id DESC LIMIT $2::bigint";

constexpr std::string_view kSqlGetRequestsFrom =
    "SELECT * FROM platform_requests WHERE site_key = $1 AND ($2::bigint = 0 OR id < $2::bigint) "
    "ORDER BY id DESC LIMIT $3::bigint";

constexpr std::string_view kSqlAnswer =
    "UPDATE platform_requests SET status = $3, answer = NULLIF($4, ''), answered_us = now_us() "
    "WHERE id = $1 AND kind = $2 AND status = 'new' RETURNING *";

}  // namespace

PlatformRequests::PlatformRequests(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {
}

int64_t PlatformRequests::AddRequest(Transaction& transaction, const NewPlatformRequest& request) {
    return DbCrud::AddRowToTableFetchInt64PrimaryKey(
        transaction, databaseHelper_, DbSchema::kPlatformRequestsTable,
        {
            { std::string(DbSchema::kPlatformRequestsSiteKey), request.siteKey },
            { std::string(DbSchema::kPlatformRequestsStudioName), request.studioName },
            { std::string(DbSchema::kPlatformRequestsSenderName), request.senderName },
            { std::string(DbSchema::kPlatformRequestsSenderRole), request.senderRole },
            { std::string(DbSchema::kPlatformRequestsSenderEmail), request.senderEmail },
            { std::string(DbSchema::kPlatformRequestsKind), request.kind },
            { std::string(DbSchema::kPlatformRequestsWords), request.words },
            { std::string(DbSchema::kPlatformRequestsPage), request.page },
            { std::string(DbSchema::kPlatformRequestsStatus),
              std::string(DbSchema::kPlatformRequestsStatusNew) },
        });
}

KeyValueTable PlatformRequests::GetRequest(Transaction& transaction, int64_t id) const {
    return DbCrud::GetRow(
        transaction, databaseHelper_, DbSchema::kPlatformRequestsTable,
        DbSchema::kPlatformRequestsId, StringFromInt(id));
}

KeyValueTableArray PlatformRequests::GetRequests(
    Transaction& transaction, int64_t beforeId, int64_t limit) const {
    return transaction.RunSqlStatementReturningKeyValueTableArray(
        kSqlGetRequests, StringFromInt(beforeId), StringFromInt(limit));
}

KeyValueTableArray PlatformRequests::GetRequestsFrom(
    Transaction& transaction, std::string_view siteKey, int64_t beforeId, int64_t limit) const {
    return transaction.RunSqlStatementReturningKeyValueTableArray(
        kSqlGetRequestsFrom, siteKey, StringFromInt(beforeId), StringFromInt(limit));
}

KeyValueTable PlatformRequests::Answer(
    Transaction& transaction, int64_t id, std::string_view kind, std::string_view status,
    std::string_view answer) {
    const KeyValueTableArray rows = transaction.RunSqlStatementReturningKeyValueTableArray(
        kSqlAnswer, StringFromInt(id), kind, status, answer);
    return rows.empty() ? KeyValueTable{} : rows.front();
}

}  // namespace TableHelpers
