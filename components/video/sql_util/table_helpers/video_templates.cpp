#include "sql_util/table_helpers/video_templates.h"

#include <string>

#include "db_schema/video_templates.h"
#include "sql_util/database_access/database_crud_helpers.h"
#include "util/types.h"

namespace TableHelpers {

VideoTemplates::VideoTemplates(DatabaseHelper databaseHelper) : databaseHelper_(databaseHelper) {}

int64_t VideoTemplates::AddTemplate(Transaction& transaction, const KeyValueTable& row) {
    return DbCrud::AddRowToTableFetchInt64PrimaryKey(
        transaction, databaseHelper_, DbSchema::kVideoTemplatesTable, row);
}

KeyValueTable VideoTemplates::GetTemplate(Transaction& transaction, int64_t templateId) const {
    return DbCrud::GetRow(
        transaction, databaseHelper_, DbSchema::kVideoTemplatesTable,
        DbSchema::kVideoTemplatesId, StringFromInt(templateId));
}

KeyValueTableArray VideoTemplates::ListAll(Transaction& transaction) const {
    return transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT id, name, kind, design, is_default, assets, created_at, updated_at "
        "FROM video_templates ORDER BY kind, name, id");
}

bool VideoTemplates::UpdateTemplate(
    Transaction& transaction, int64_t templateId, const KeyValueTable& changes) {
    if (GetTemplate(transaction, templateId).empty()) {
        return false;
    }
    KeyValueTable row = changes;
    // Read first and passed as a value; see Videos::UpdateVideo.
    row[std::string(DbSchema::kVideoTemplatesUpdatedAt)] =
        transaction.RunSqlStatementReturningOneValue("SELECT now_us()");
    DbCrud::UpdateRow(
        transaction, databaseHelper_, DbSchema::kVideoTemplatesTable,
        DbSchema::kVideoTemplatesId, StringFromInt(templateId), row);
    return true;
}

void VideoTemplates::ClearDefault(Transaction& transaction, std::string_view kind) {
    transaction.RunSqlStatement(
        "UPDATE video_templates SET is_default = false WHERE kind = $1 AND is_default",
        std::string(kind));
}

bool VideoTemplates::DeleteTemplate(Transaction& transaction, int64_t templateId) {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
        "DELETE FROM video_templates WHERE id = $1::bigint RETURNING id",
        StringFromInt(templateId)).empty();
}

void VideoTemplates::LockForWriting(Transaction& transaction) {
    transaction.RunSqlStatement("LOCK TABLE video_templates IN SHARE ROW EXCLUSIVE MODE");
}

}  // namespace TableHelpers
