#include "assistant_notice_acknowledgements.h"

#include <string>
#include <string_view>

#include "db_schema/assistant_tables.h"
#include "sql_util/database_access/database_crud_helpers.h"
#include "util/types.h"

namespace TableHelpers {

namespace {

constexpr std::string_view kSqlAcknowledge =
    "INSERT INTO assistant_notice_acknowledgements (person_id, notice_version) VALUES ($1, $2) "
    "ON CONFLICT (person_id, notice_version) DO NOTHING";

}  // namespace

AssistantNoticeAcknowledgements::AssistantNoticeAcknowledgements(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {
}

void AssistantNoticeAcknowledgements::Acknowledge(
    Transaction& transaction, int64_t personId, int noticeVersion) {
    transaction.RunSqlStatement(
        kSqlAcknowledge, StringFromInt(personId), StringFromInt(noticeVersion));
}

bool AssistantNoticeAcknowledgements::HasAcknowledged(
    Transaction& transaction, int64_t personId, int noticeVersion) const {
    return !DbCrud::LookupRowByValues(
                transaction, databaseHelper_, DbSchema::kAssistantNoticeAcknowledgementsTable,
                {
                    { std::string(DbSchema::kAssistantNoticeAcknowledgementsPersonId),
                      StringFromInt(personId) },
                    { std::string(DbSchema::kAssistantNoticeAcknowledgementsNoticeVersion),
                      StringFromInt(noticeVersion) },
                }).empty();
}

}  // namespace TableHelpers
