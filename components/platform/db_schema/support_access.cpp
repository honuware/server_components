#include "support_access.h"

#include "tenants.h"

namespace DbSchema {

void MakeSupportSignInsTable(DatabaseInfo databaseInfo) {
    constexpr std::string_view table = kSupportSignInsTable;
    databaseInfo.AddTable(table);
    databaseInfo.AddColumnPrimaryKey(table, kSupportSignInsId, DB_TYPE_BIGSERIAL);
    databaseInfo.AddColumnUnique(table, kSupportSignInsTokenHash, DB_TYPE_STRING);
    databaseInfo.AddColumnForeignKeyRef(kTenantsTable, kTenantsId, table, kSupportSignInsTenantId);
    databaseInfo.AddColumnSimple(table, kSupportSignInsOperatorPersonId, DB_TYPE_BIGINT);
    databaseInfo.AddColumnSimple(table, kSupportSignInsOperatorName, DB_TYPE_STRING);
    databaseInfo.AddColumnSimple(table, kSupportSignInsReason, DB_TYPE_STRING);
    databaseInfo.AddColumnNotNullableWithDefault(
        table, kSupportSignInsCreatedUs, DB_TYPE_BIGINT, kDatabaseInfoDefaultNow);
    databaseInfo.AddColumnSimple(table, kSupportSignInsExpiresUs, DB_TYPE_BIGINT);
    databaseInfo.AddColumnNullable(table, kSupportSignInsUsedUs, DB_TYPE_BIGINT);
    databaseInfo.AddColumnNullable(table, kSupportSignInsSessionHash, DB_TYPE_STRING);
}

void MakeSupportEventsTable(DatabaseInfo databaseInfo) {
    constexpr std::string_view table = kSupportEventsTable;
    databaseInfo.AddTable(table);
    databaseInfo.AddColumnPrimaryKey(table, kSupportEventsId, DB_TYPE_BIGSERIAL);
    databaseInfo.AddColumnForeignKeyRef(
        kSupportSignInsTable, kSupportSignInsId, table, kSupportEventsSignInId);
    databaseInfo.AddColumnForeignKeyRef(kTenantsTable, kTenantsId, table, kSupportEventsTenantId);
    databaseInfo.AddColumnSimple(table, kSupportEventsOperatorPersonId, DB_TYPE_BIGINT);
    databaseInfo.AddColumnSimple(table, kSupportEventsOperatorName, DB_TYPE_STRING);
    databaseInfo.AddColumnSimple(table, kSupportEventsReason, DB_TYPE_STRING);
    databaseInfo.AddColumnSimple(table, kSupportEventsKind, DB_TYPE_STRING);
    databaseInfo.AddColumnNotNullableWithDefault(
        table, kSupportEventsWhenUs, DB_TYPE_BIGINT, kDatabaseInfoDefaultNow);
    databaseInfo.AddColumnNullable(table, kSupportEventsUntilUs, DB_TYPE_BIGINT);
    databaseInfo.AddCheckConstraint(table, kSupportEventsKindCheck,
        std::string(kSupportEventsKind) + " IN ('" + std::string(kSupportEventStarted) + "', '" +
            std::string(kSupportEventEnded) + "')");
    databaseInfo.AddNamedUniqueConstraint(
        table, kSupportEventsOnce, kSupportEventsSignInId, kSupportEventsKind);
}

std::vector<std::string> SupportEventsAppendOnlySql() {
    return {
        "CREATE OR REPLACE FUNCTION refuse_support_events_change() RETURNS trigger "
        "LANGUAGE plpgsql AS $$ BEGIN "
        "RAISE EXCEPTION 'support_events rows are never changed or removed'; "
        "END; $$",
        "DROP TRIGGER IF EXISTS support_events_append_only ON support_events",
        // By row: removing a site whose setup failed cascades to here, and has to
        // work when support never opened it.
        "CREATE TRIGGER support_events_append_only "
        "BEFORE UPDATE OR DELETE ON support_events "
        "FOR EACH ROW EXECUTE FUNCTION refuse_support_events_change()",
        "DROP TRIGGER IF EXISTS support_events_no_truncate ON support_events",
        "CREATE TRIGGER support_events_no_truncate BEFORE TRUNCATE ON support_events "
        "FOR EACH STATEMENT EXECUTE FUNCTION refuse_support_events_change()",
    };
}

}  // namespace DbSchema
