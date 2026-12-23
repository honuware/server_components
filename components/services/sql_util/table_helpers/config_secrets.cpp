#include "sql_util/table_helpers/config_secrets.h"
#include "sql_util/database_access/database_crud_helpers.h"
#include "db_schema/config_secrets.h"
#include "util/secrets/site_settings_generation.h"

namespace TableHelpers {

namespace {

// The names arrive as one newline-separated parameter, so the statement
// needs no array literal and no quoting.
constexpr std::string_view kSqlLookupSecrets =
    "SELECT name, value FROM config_secrets "
    "WHERE name = ANY(string_to_array($1, E'\\n'))";

}  // namespace

ConfigSecrets::ConfigSecrets(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {}

void ConfigSecrets::AddSecret(
    Transaction& transaction, 
    std::string_view name, 
    std::string_view value) {
    DbCrud::DeleteRow(
        transaction, databaseHelper_, DbSchema::kConfigSecretsTable,
        DbSchema::kConfigSecretsName, name);
    KeyValueTable row = {
        {std::string(DbSchema::kConfigSecretsName), std::string(name)},
        {std::string(DbSchema::kConfigSecretsValue), std::string(value)}
    };
    DbCrud::AddRowToTable(
        transaction, databaseHelper_, DbSchema::kConfigSecretsTable, row);
    // Beta feedback 9.2: a site's public settings are built from these rows.
    Secrets::NoteSiteSettingsChanged();
}

KeyValueTable ConfigSecrets::LookupSecrets(
    Transaction& transaction, const std::vector<std::string_view>& names) {
    KeyValueTable values = LookupStoredSecrets(transaction, names);
    for (std::string_view name : names) {
        values.try_emplace(std::string(name));
    }
    return values;
}

KeyValueTable ConfigSecrets::LookupStoredSecrets(
    Transaction& transaction, const std::vector<std::string_view>& names) {
    KeyValueTable values;
    std::string joined;
    for (std::string_view name : names) {
        if (name.find('\n') != std::string_view::npos) {
            continue;
        }
        if (!joined.empty()) {
            joined += '\n';
        }
        joined += name;
    }
    if (joined.empty()) {
        return values;
    }
    for (const KeyValueTable& row : transaction.RunSqlStatementReturningKeyValueTableArray(
             std::string(kSqlLookupSecrets), joined)) {
        values[row.at(std::string(DbSchema::kConfigSecretsName))] =
            row.at(std::string(DbSchema::kConfigSecretsValue));
    }
    return values;
}

std::string ConfigSecrets::LookupSecret(
    Transaction& transaction, std::string_view name) {
    KeyValueTable row = DbCrud::LookupRowByValue(
        transaction, databaseHelper_, DbSchema::kConfigSecretsTable, 
        DbSchema::kConfigSecretsName, name);
    if (!row.empty()) {
        return row.at(std::string(DbSchema::kConfigSecretsValue));
    }
    return std::string();
}

} // namespace TableHelpers