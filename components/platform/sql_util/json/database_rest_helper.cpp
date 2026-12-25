#include "database_rest_helper.h"

#include <map>
#include <set>
#include <utility>

#include "util/json_util.h"
#include "util/json_value.h"
#include "sql_util/database_access/database_util.h"
#include "sql_util/database_access/database_metadata.h"
#include "sql_util/database_access/database_crud_helpers.h"
#include "sql_util/table_helpers/admin_table_friendly_names.h"
#include "db_schema/admin_table_friendly_names.h"
#include "sql_util/table_helpers/admin_column_friendly_names.h"
#include "sql_util/table_helpers/admin_column_data_info.h"
#include "sql_util/table_helpers/admin_enum_values.h"
#include "sql_util/table_helpers/admin_column_enums.h"
#include "db_schema/admin_column_friendly_names.h"
#include "db_schema/admin_column_data_info.h"
#include "db_schema/admin_column_enums.h"
#include "db_schema/admin_enum_values.h"
#include "sql_util/table_helpers/people.h"
#include "sql_util/table_helpers/photo_support_tables.h"
#include "db_schema/people.h"
#include "db_schema/photos.h"

namespace {

    // The rows no list, page, count or picker gives: the platform's support
    // person isn't one of the site's people. A single row asked for by its id
    // is still given, so whatever support did can say who did it.
    KeyValueTable ExcludedFromLists(std::string_view tableName) {
        if (tableName != DbSchema::kPeopleTable) {
            return {};
        }
        return {{std::string(DbSchema::kPeopleEmail),
            std::string(TableHelpers::kSupportPersonEmail)}};
    }

    // A page of a table's rows, without those.
    KeyValueTableArray ListedRows(
        Transaction& transaction, DatabaseHelper databaseHelper, std::string_view tableName,
        std::string_view columnName, bool asc, int pageSize, int page) {
        const KeyValueTable excluded = ExcludedFromLists(tableName);
        return excluded.empty()
            ? DbCrud::GetRowsByColumn(
                transaction, databaseHelper, tableName, columnName, asc, pageSize, page)
            : DbCrud::GetRowsByValues(transaction, databaseHelper, tableName, columnName, {},
                asc, pageSize, page, nullptr, excluded);
    }

    StringSet StringSetFromColumnInfoList(
        const DbSchema::ColumnInfoList& columnInfoList) {
        StringSet stringSet;
        for (const DbSchema::ColumnInfo& columnInfo : columnInfoList) {
            stringSet.insert(columnInfo.GetColumnName());
        }
        return stringSet;
    }

    // A NOT NULL text column refuses NULL, so an empty string is the only
    // way to clear it: UpdateTableValue writes it as-is instead of as NULL.
    bool KeepsEmptyString(const DbSchema::ColumnInfo& columnInfo) {
        if (columnInfo.IsNullable()) {
            return false;
        }
        DatabaseTypes databaseType = columnInfo.GetDatabaseType();
        return databaseType == DB_TYPE_STRING || databaseType == DB_TYPE_CITEXT;
    }

    KeyValueTable KeyValueTableFromJsonValue(
        const DbSchema::DatabaseInfo& databaseInfo,
        std::string_view tableName,
        const Json::Value& jsonValue) {
        KeyValueTable keyValueTable;
        const DbSchema::TableInfo& tableInfo =
            databaseInfo.GetTableInfo(tableName);
        const DbSchema::ColumnInfoList& columnInfoList = tableInfo.GetColumns();
        StringSet columnsStringSet = StringSetFromColumnInfoList(columnInfoList);
        if (!jsonValue.HasChildren()) {
            throw std::invalid_argument("DatabaseRESTHelper::AddTableValue - expected JSON object");
        }
        for (const auto& [key, value] : jsonValue.GetChildren()) {
            if (!SetContains(columnsStringSet, key)) {
                std::stringstream ss;
                ss << "DatabaseRESTHelper::AddTableValue - invalid key: "
                    << key;
                throw std::invalid_argument(ss.str());
            }
            if(value.Is<std::string>()) {
                keyValueTable.insert({ key, value.Get<std::string>() });
                continue;
            }
            keyValueTable.insert({ key, value.ToSimpleString()});
        }
        return keyValueTable;
    }

    // Batch-loaded admin column metadata. get_db_schema used to run several DB
    // queries PER COLUMN (friendly name + data info + an enum-binding check) across
    // every visible table, so the admin portal's first load took ~10s on a modest
    // schema. Loading each admin_* metadata table ONCE into these maps and reading
    // them from memory collapses that to a handful of queries total.
    struct AdminMetadataCache {
        std::map<std::pair<std::string, std::string>, std::string> columnFriendlyNames;
        std::map<std::pair<std::string, std::string>, KeyValueTable> columnDataInfo;
        std::map<std::string, KeyValueTable> columnEnumsByDataInfoId;
        std::map<std::string, KeyValueTableArray> enumValuesByEnumId;
    };

    AdminMetadataCache LoadAdminMetadataCache(
        Transaction& transaction,
        TableHelpers::AdminColumnFriendlyNames& adminColumnFriendlyNames,
        TableHelpers::AdminColumnDataInfo& adminColumnDataInfo,
        TableHelpers::AdminEnumValues& adminEnumValues,
        TableHelpers::AdminColumnEnums& adminColumnEnums) {
        AdminMetadataCache cache;
        for (const KeyValueTable& row :
             adminColumnFriendlyNames.GetAdminColumnFriendlyNames(transaction)) {
            cache.columnFriendlyNames[{
                row.at(static_cast<std::string>(DbSchema::kAdminColumnFriendlyNamesTableName)),
                row.at(static_cast<std::string>(DbSchema::kAdminColumnFriendlyNamesColumnName))}] =
                row.at(static_cast<std::string>(DbSchema::kAdminColumnFriendlyNamesFriendlyName));
        }
        for (const KeyValueTable& row :
             adminColumnDataInfo.GetAdminColumnDataInfos(transaction)) {
            cache.columnDataInfo[{
                row.at(static_cast<std::string>(DbSchema::kAdminColumnDataInfoTableName)),
                row.at(static_cast<std::string>(DbSchema::kAdminColumnDataInfoColumnName))}] = row;
        }
        // Enum bindings key off admin_column_data_info.id; collect the referenced
        // enum ids so we fetch values only for enums actually in use (usually none —
        // the framework seeds no enums).
        std::set<std::string> enumIdsInUse;
        for (const KeyValueTable& row :
             adminColumnEnums.GetAdminColumnEnums(transaction)) {
            const std::string dataInfoId =
                row.at(static_cast<std::string>(DbSchema::kAdminColumnEnumsAdminColumnDataInfoId));
            const std::string enumId =
                row.at(static_cast<std::string>(DbSchema::kAdminColumnEnumsAdminEnumId));
            cache.columnEnumsByDataInfoId[dataInfoId] = row;
            enumIdsInUse.insert(enumId);
        }
        for (const std::string& enumId : enumIdsInUse) {
            cache.enumValuesByEnumId[enumId] =
                adminEnumValues.GetAdminEnumValuesByEnumId(transaction, std::stoll(enumId));
        }
        return cache;
    }

    Json::Value GenerateColumnMetadata(
        const DbSchema::ColumnInfo& columnInfo,
        std::string_view tableName,
        const AdminMetadataCache& cache) {
        Json::Value column;
        column["column_name"] = columnInfo.GetColumnName();
        column["type"] = columnInfo.GetSqlType();
        column["primary_key"] = Json::StringFromBool(columnInfo.IsPrimaryKey());
        column["unique"] = Json::StringFromBool(columnInfo.IsUnique());
        column["nullable"] = Json::StringFromBool(columnInfo.IsNullable());
        const std::pair<std::string, std::string> key{
            std::string(tableName), std::string(columnInfo.GetColumnName())};
        auto friendlyIt = cache.columnFriendlyNames.find(key);
        column["column_friendly_name"] = friendlyIt != cache.columnFriendlyNames.end()
            ? friendlyIt->second
            : std::string();
        auto dataInfoIt = cache.columnDataInfo.find(key);
        if (dataInfoIt != cache.columnDataInfo.end()) {
            const KeyValueTable& keyValueTable = dataInfoIt->second;
            column["label"] = keyValueTable.at(
                static_cast<std::string>(DbSchema::kAdminColumnDataInfoLabel));
            column["hint"] = keyValueTable.at(
                static_cast<std::string>(DbSchema::kAdminColumnDataInfoHint));
            column["place_holder"] = keyValueTable.at(
                static_cast<std::string>(DbSchema::kAdminColumnDataInfoPlaceHolder));
            column["regex"] = keyValueTable.at(
                static_cast<std::string>(DbSchema::kAdminColumnDataInfoRegex));
            column["html_input_type"] = keyValueTable.at(
                static_cast<std::string>(DbSchema::kAdminColumnDataInfoHtmlInputType));
            // The form stars a required field and refuses to save it empty.
            // A column the database lets be empty is optional whatever its
            // row here says: seeds have marked optional dates and text boxes
            // required, and they showed the star.
            column["required"] = columnInfo.IsNullable()
                ? std::string("f")
                : keyValueTable.at(
                    static_cast<std::string>(DbSchema::kAdminColumnDataInfoRequired));
            column["max_length"] = keyValueTable.at(
                static_cast<std::string>(DbSchema::kAdminColumnDataInfoMaxLength));
            column["default_value"] = keyValueTable.at(
                static_cast<std::string>(DbSchema::kAdminColumnDataInfoDefaultValue));
            column["rows"] = keyValueTable.at(
                static_cast<std::string>(DbSchema::kAdminColumnDataInfoRows));
            std::string hiddenVal = keyValueTable.at(
                static_cast<std::string>(DbSchema::kAdminColumnDataInfoHidden));
            column["hidden"] = hiddenVal.empty() ? "f" : hiddenVal;
            std::string readonlyVal = keyValueTable.at(
                static_cast<std::string>(DbSchema::kAdminColumnDataInfoReadonly));
            column["readonly"] = readonlyVal.empty() ? "f" : readonlyVal;

            // Enum binding (looked up in memory, keyed by admin_column_data_info.id).
            const std::string columnDataInfoId = keyValueTable.at(
                static_cast<std::string>(DbSchema::kAdminColumnDataInfoColumnDataInfoId));
            auto enumIt = cache.columnEnumsByDataInfoId.find(columnDataInfoId);
            if (enumIt != cache.columnEnumsByDataInfoId.end()) {
                column["html_input_type"] = "enum";
                const std::string enumId = enumIt->second.at(
                    static_cast<std::string>(DbSchema::kAdminColumnEnumsAdminEnumId));
                Json::JsonArray enumValuesArray;
                auto valuesIt = cache.enumValuesByEnumId.find(enumId);
                if (valuesIt != cache.enumValuesByEnumId.end()) {
                    for (const auto& enumValue : valuesIt->second) {
                        enumValuesArray.push_back(Json::Value(
                            enumValue.at(static_cast<std::string>(DbSchema::kAdminEnumValuesName))));
                    }
                }
                column["enum_values"] = Json::Value(std::move(enumValuesArray));
            }
        } else {
            column["label"] = "";
            column["hint"] = "";
            column["place_holder"] = "";
            column["regex"] = "";
            column["html_input_type"] = "";
            column["required"] = "f";
            column["max_length"] = "";
            column["default_value"] = "";
            column["rows"] = "1";
            column["hidden"] = "f";
            column["readonly"] = "f";
        }
        return column;
    }

    Json::Value GenerateColumnArrayMetadata(
        const DbSchema::TableInfo& tableInfo,
        const AdminMetadataCache& cache) {
        Json::Value columnArray;
        std::vector<Json::Value> columnList;
        for (const DbSchema::ColumnInfo& columnInfo : tableInfo.GetColumns()) {
            columnList.push_back(GenerateColumnMetadata(
                columnInfo, tableInfo.GetTableName(), cache));
        }
        columnArray = std::move(columnList);
        return columnArray;
    }

    Json::Value GenerateForeignKeyRefMetadata(
        std::string_view columnName,
        std::string_view parentTableName,
        std::string_view parentColumnName) {
        Json::Value foreignKeyRef;
        foreignKeyRef["column_name"] = std::string(columnName);
        foreignKeyRef["parent_column_name"] = std::string(parentColumnName);
        foreignKeyRef["parent_table_name"] = std::string(parentTableName);
        return foreignKeyRef;
    }

    Json::Value GenerateForeignKeyArrayMetadata(
        const DbSchema::TableInfo& tableInfo,
        const DbSchema::ForeignKeyManager& foreignKeyManager) {
        Json::Value foreignKeyRefArray;
        std::vector<Json::Value> foreignKeyRefList;
        for (const DbSchema::ColumnInfo& columnInfo : tableInfo.GetColumns()) {
            DbSchema::TableColumnPair tableColumnPair{ 
                tableInfo.GetTableName(), columnInfo.GetColumnName() };
            if (foreignKeyManager.HasForeignReference(tableColumnPair)) {
                const auto& [
                    parentTableName, 
                    parentColumnName] =
                    foreignKeyManager.GetForeignReferenceOfField(
                        tableColumnPair);
                foreignKeyRefList.push_back(
                    GenerateForeignKeyRefMetadata(
                        columnInfo.GetColumnName(), 
                        parentTableName, 
                        parentColumnName));
            }
        }
        foreignKeyRefArray = std::move(foreignKeyRefList);
        return foreignKeyRefArray;
    }

    Json::Value GenerateTableMetadata(
        Transaction& transaction,
        const DbSchema::DatabaseInfo& databaseInfo,
        TableHelpers::AdminTableFriendlyNames& adminTableFriendlyNames,
        const AdminMetadataCache& cache,
        std::string_view tableName,
        const StringSet& photoSupportedTables) {
        Json::Value table;
        const DbSchema::ForeignKeyManager& foreignKeyManager =
            databaseInfo.GetForeignKeyManager();
        const DbSchema::TableInfo& tableInfo =
            databaseInfo.GetTableInfo(tableName);
        std::string tableFriendlyName;
        std::string description;
        KeyValueTable keyValueTable;
        if (adminTableFriendlyNames.GetAdminTableFriendlyName(
            transaction, tableName, keyValueTable) && !keyValueTable.empty()) {
            tableFriendlyName = keyValueTable.at(
                static_cast<std::string>(DbSchema::kAdminTableFriendlyNamesFriendlyName));
            description = keyValueTable.at(
                static_cast<std::string>(DbSchema::kAdminTableFriendlyNamesDescription));
        }
        else {
            tableFriendlyName = tableInfo.GetTableName();
        }
        table["columns"] = GenerateColumnArrayMetadata(tableInfo, cache);
        table["description"] = description;
        table["foreign_keys"] = GenerateForeignKeyArrayMetadata(
            tableInfo, foreignKeyManager);
        table["primary_key"] = tableInfo.GetPrimaryKey();
        table["table_friendly_name"] = tableFriendlyName;
        table["table_name"] = std::string(tableName);
        if (SetContains(photoSupportedTables, std::string(tableName))) {
            table["has_photo_support"] = Json::StringFromBool(true);
        }
        return table;
    }

    Json::Value GenerateTableArrayMetadata(
        Transaction& transaction,
        const DbSchema::DatabaseInfo& databaseInfo,
        TableHelpers::AdminTableFriendlyNames& adminTableFriendlyNames,
        const AdminMetadataCache& cache,
        const StringSet& allowedTablesStringSet,
        const StringSet& photoSupportedTables) {
        Json::Value tableArray;
        std::vector<Json::Value> tableList;
        for (const std::string& tableName : databaseInfo.GetAllTables()) {
            if (SetContains(allowedTablesStringSet, tableName)) {
                tableList.push_back(GenerateTableMetadata(
                    transaction,
                    databaseInfo,
                    adminTableFriendlyNames,
                    cache,
                    tableName,
                    photoSupportedTables));
            }
        }
        tableArray = std::move(tableList);
        return tableArray;
    }

    Json::Value GenerateRootTablesArrayMetadata(
        const StringArray& rootTables,
        const StringSet& allowedTablesStringSet) {
        Json::Value rootTablesArray;
        std::vector<Json::Value> rootTablesList;
        for (const std::string& tableName : rootTables) {
            if (SetContains(allowedTablesStringSet, tableName)) {
                rootTablesList.push_back(Json::Value(tableName));
            }
        }
        rootTablesArray = std::move(rootTablesList);
        return rootTablesArray;
    }

    Json::Value GenerateNestedTablesArrayMetadata(
        const StringArray& nestedTables,
        const StringSet& allowedTablesStringSet) {
        Json::Value nestedTablesArray;
        std::vector<Json::Value> nestedTablesList;
        for (const std::string& tableName : nestedTables) {
            if (SetContains(allowedTablesStringSet, tableName)) {
                nestedTablesList.push_back(Json::Value(tableName));
            }
        }
        nestedTablesArray = std::move(nestedTablesList);
        return nestedTablesArray;
    }


}  // namespace

DatabaseRESTHelper::DatabaseRESTHelper(
    DatabaseHelper databaseHelper,
    TableHelpers::ColumnRedactionSet columnRedactions /* = {} */)
    : databaseHelper_(databaseHelper),
      columnRedactions_(std::move(columnRedactions)) {
}

void DatabaseRESTHelper::ApplyRedactions(
    std::string_view tableName, KeyValueTable& row) const {
    if (columnRedactions_.empty()) return;
    std::string tableKey(tableName);
    for (auto it = row.begin(); it != row.end(); ) {
        if (columnRedactions_.count({ tableKey, it->first }) > 0) {
            it = row.erase(it);
        } else {
            ++it;
        }
    }
}

void DatabaseRESTHelper::ApplyRedactions(
    std::string_view tableName, KeyValueTableArray& rows) const {
    if (columnRedactions_.empty()) return;
    for (KeyValueTable& row : rows) {
        ApplyRedactions(tableName, row);
    }
}

void DatabaseRESTHelper::AddTableValue(
    Transaction& transaction,
    const DbSchema::DatabaseInfo& databaseInfo,
    std::string_view tableName,
    const Json::Value& jsonValue) {
    KeyValueTable keyValueTable = KeyValueTableFromJsonValue(
        databaseInfo, tableName, jsonValue);
    DbCrud::AddRowToTable(transaction, databaseHelper_, tableName, keyValueTable);
}

Json::Value DatabaseRESTHelper::AddTableValueFetchPrimaryKey(
    Transaction& transaction,
    const DbSchema::DatabaseInfo& databaseInfo,
    std::string_view tableName,
    const Json::Value& jsonValue) {
    const DbSchema::TableInfo& tableInfo =
        databaseInfo.GetTableInfo(tableName);
    if (!tableInfo.IsPrimaryKey()) {
        std::stringstream ss;
        ss << "DatabaseRESTHelper::AddTableValueFetchPrimaryKey called on "
            << "table with no primary key: " << tableName;
        throw std::invalid_argument(ss.str());
    }
    KeyValueTable keyValueTable = KeyValueTableFromJsonValue(
        databaseInfo, tableName, jsonValue);
    int64_t id = DbCrud::AddRowToTableFetchInt64PrimaryKey(
        transaction, databaseHelper_, tableName, keyValueTable);
    std::stringstream ss;
    ss << id;
    Json::JsonObject value;
    value[tableInfo.GetPrimaryKey()] = ss.str();
    return Json::Value(std::move(value));
}


Json::Value DatabaseRESTHelper::GetTableValues(
    Transaction& transaction, std::string_view tableName) {
    KeyValueTableArray keyValueTableArray = DbCrud::GetTableRows(
        transaction, databaseHelper_, tableName);
    for (const auto& [column, excluded] : ExcludedFromLists(tableName)) {
        std::erase_if(keyValueTableArray, [&](const KeyValueTable& row) {
            return StringToLower(row.at(column)) == excluded;
        });
    }
    ApplyRedactions(tableName, keyValueTableArray);
    DataResults dataResults = MakeDataResultsFromKeyValueTableArray(
        keyValueTableArray);
    return Json::JsonFromDataResults(dataResults);
}

Json::Value DatabaseRESTHelper::GetRowsByColumn(
    Transaction& transaction,
    std::string_view tableName,
    std::string_view columnName,
    bool asc,
    int pageSize,
    int page) {
    KeyValueTableArray keyValueTableArray = ListedRows(
        transaction, databaseHelper_, tableName,
        columnName, asc, pageSize, page);
    ApplyRedactions(tableName, keyValueTableArray);
    DataResults dataResults = MakeDataResultsFromKeyValueTableArray(keyValueTableArray);
    return Json::JsonFromDataResults(dataResults);
}

Json::Value DatabaseRESTHelper::GetRowsByColumnWithCount(
    Transaction& transaction,
    std::string_view tableName,
    std::string_view columnName,
    bool asc,
    int pageSize,
    int page) {
    KeyValueTableArray keyValueTableArray = ListedRows(
        transaction, databaseHelper_, tableName,
        columnName, asc, pageSize, page);
    ApplyRedactions(tableName, keyValueTableArray);
    int64_t totalCount = DbCrud::GetTableRowCount(
        transaction, databaseHelper_, tableName);
    if (const KeyValueTable excluded = ExcludedFromLists(tableName); !excluded.empty()) {
        totalCount -= static_cast<int64_t>(DbCrud::GetRowsByValuesWithOrderBy(transaction,
            databaseHelper_, tableName, excluded, excluded.begin()->first, true).size());
    }
    DataResultsWithCount dataResultsWithCount;
    dataResultsWithCount.dataResults = MakeDataResultsFromKeyValueTableArray(keyValueTableArray);
    dataResultsWithCount.totalCount = totalCount;
    return Json::JsonFromDataResultsWithCount(dataResultsWithCount);
}

Json::Value DatabaseRESTHelper::GetRowsByValuesWithCount(
    Transaction& transaction,
    std::string_view tableName,
    std::string_view sortColumnName,
    const KeyValueTable& lookupValues,
    bool asc,
    int pageSize,
    int page) {
    int64_t totalCount = 0;
    KeyValueTableArray keyValueTableArray = DbCrud::GetRowsByValues(
        transaction, databaseHelper_, tableName,
        sortColumnName, lookupValues, asc, pageSize, page, &totalCount,
        ExcludedFromLists(tableName));
    ApplyRedactions(tableName, keyValueTableArray);
    DataResultsWithCount dataResultsWithCount;
    dataResultsWithCount.dataResults = MakeDataResultsFromKeyValueTableArray(keyValueTableArray);
    dataResultsWithCount.totalCount = totalCount;
    return Json::JsonFromDataResultsWithCount(dataResultsWithCount);
}

Json::Value DatabaseRESTHelper::GetRow(
    Transaction& transaction,
    std::string_view tableName,
    std::string_view columnName,
    std::string_view value) {
    KeyValueTable keyValueTable = DbCrud::GetRow(
        transaction, databaseHelper_, tableName, columnName, value);
    ApplyRedactions(tableName, keyValueTable);
    DataResults dataResults = MakeDataResults(keyValueTable);
    return Json::JsonFromDataResults(dataResults);
}

Json::Value DatabaseRESTHelper::GetRowByValues(
    Transaction& transaction,
    std::string_view tableName,
    const KeyValueTable& lookupValues) {
    KeyValueTable keyValueTable = DbCrud::LookupRowByValues(
        transaction, databaseHelper_, tableName, lookupValues);
    ApplyRedactions(tableName, keyValueTable);
    DataResults dataResults = MakeDataResults(keyValueTable);
    return Json::JsonFromDataResults(dataResults);
}

Json::Value DatabaseRESTHelper::GetTableValue(
    Transaction& transaction,
    std::string_view tableName,
    std::string_view columnName,
    std::string_view value) {
    Json::Value result;
    KeyValueTable keyValueTable = DbCrud::LookupRowByValue(
        transaction, databaseHelper_, tableName, columnName, value);
    ApplyRedactions(tableName, keyValueTable);
    for (const auto& [key, value] : keyValueTable) {
        result[key] = value;
    }
    return result;
}

void DatabaseRESTHelper::UpdateTableValue(
    Transaction& transaction,
    const DbSchema::DatabaseInfo& databaseInfo,
    std::string_view tableName,
    std::string_view columnName,
    std::string_view value,
    const Json::Value& jsonValue) {
    KeyValueTable keyValueTable = KeyValueTableFromJsonValue(
        databaseInfo, tableName, jsonValue);

    // Separate empty string values — these should become SQL NULL.
    // Empty strings cannot be cast to non-text types (BIGINT, etc.)
    // and generally represent "no value" intent from the client.
    // A NOT NULL text column keeps its empty string (KeepsEmptyString).
    const DbSchema::TableInfo& tableInfo = databaseInfo.GetTableInfo(tableName);
    StringArray nullColumns;
    for (auto it = keyValueTable.begin(); it != keyValueTable.end(); ) {
        if (it->second.empty() &&
            !KeepsEmptyString(tableInfo.GetColumn(it->first))) {
            nullColumns.push_back(it->first);
            it = keyValueTable.erase(it);
        } else {
            ++it;
        }
    }

    if (!keyValueTable.empty()) {
        DbCrud::UpdateRow(
            transaction, databaseHelper_, tableName, columnName, value,
            keyValueTable);
    }

    for (const auto& col : nullColumns) {
        ExecParamsHelper params;
        std::string idParam = params.AddParam(value);
        std::string sql = "UPDATE ";
        sql += EscSqlTableName(databaseHelper_, tableName);
        sql += " SET ";
        sql += EscSqlColumnName(databaseHelper_, col);
        sql += " = NULL WHERE ";
        sql += EscSqlColumnName(databaseHelper_, columnName);
        sql += " = ";
        sql += idParam;
        transaction.RunSqlStatementHelper(sql, params);
    }
}

void DatabaseRESTHelper::DeleteTableValue(
    Transaction& transaction,
    const DbSchema::DatabaseInfo& databaseInfo,
    std::string_view tableName,
    std::string_view columnName,
    std::string_view value) {
    DbCrud::DeleteRow(transaction, databaseHelper_, tableName, columnName, value);
}

Json::Value DatabaseRESTHelper::GetFkOptions(
    Transaction& transaction,
    std::string_view tableName,
    std::string_view primaryKeyColumn,
    std::string_view displayTemplate,
    std::string_view searchText,
    int pageSize) {

    KeyValueTableArray rows;
    int64_t totalCount = 0;

    if (searchText.empty()) {
        // No search text — return first pageSize rows sorted by primary key
        rows = DbCrud::GetRowsByValues(
            transaction, databaseHelper_, tableName, primaryKeyColumn,
            {}, true, pageSize, 0, &totalCount, ExcludedFromLists(tableName));
    } else {
        // Parse template to find searchable columns
        StringArray searchColumns = DbCrud::ParseTemplateColumns(displayTemplate);
        if (searchColumns.empty()) {
            searchColumns.push_back(std::string(primaryKeyColumn));
        }
        rows = DbCrud::SearchRowsByILike(
            transaction, databaseHelper_, tableName, primaryKeyColumn,
            searchColumns, searchText, true, pageSize, 0, &totalCount,
            ExcludedFromLists(tableName));
    }

    // Resolve display text for each row
    KeyValueTable displayValues = DbCrud::ResolveDisplayValues(
        rows, primaryKeyColumn, displayTemplate);

    // Build response
    Json::JsonArray options;
    std::string pkCol(primaryKeyColumn);
    for (const KeyValueTable& row : rows) {
        auto it = row.find(pkCol);
        if (it == row.end()) continue;
        const std::string& pkValue = it->second;
        Json::JsonObject option;
        option["value"] = pkValue;
        option["display"] = displayValues[pkValue];
        options.push_back(Json::Value(std::move(option)));
    }

    Json::JsonObject result;
    result["total_count"] = totalCount;
    result["options"] = Json::Value(std::move(options));
    return Json::Value(std::move(result));
}

Json::Value DatabaseRESTHelper::ResolveFkDisplay(
    Transaction& transaction,
    std::string_view tableName,
    std::string_view primaryKeyColumn,
    std::string_view displayTemplate,
    const StringArray& values) {

    KeyValueTableArray rows = DbCrud::LookupRowsByPrimaryKeyValues(
        transaction, databaseHelper_, tableName, primaryKeyColumn, values);

    KeyValueTable displayValues = DbCrud::ResolveDisplayValues(
        rows, primaryKeyColumn, displayTemplate);

    Json::JsonObject resolved;
    for (const auto& [pkValue, displayText] : displayValues) {
        resolved[pkValue] = displayText;
    }

    Json::JsonObject result;
    result["resolved"] = Json::Value(std::move(resolved));
    return Json::Value(std::move(result));
}

Json::Value DatabaseRESTHelper::DatabaseMetadata(
    Transaction& transaction,
    const DbSchema::DatabaseInfo& databaseInfo,
    const StringArray& allowedTables,
    const StringArray& rootTables,
    const StringArray& nestedTables,
    TableHelpers::AdminTableFriendlyNames& adminTableFriendlyNames,
    TableHelpers::AdminColumnFriendlyNames& adminColumnFriendlyNames,
    TableHelpers::AdminColumnDataInfo& adminColumnDataInfo,
    TableHelpers::AdminEnumValues& adminEnumValues,
    TableHelpers::AdminColumnEnums& adminColumnEnums,
    const KeyValueTable& displayTemplates /*= {}*/,
    int fkPickerPreloadThreshold /*= 50*/) {
    Json::Value databaseMetadata;
    StringSet stringSetAllowedTables = StringSetFromStringArray(
        allowedTables);

    // Query photo-supported tables (safely check if table exists first)
    StringSet photoSupportedTables;
    std::string photoTableExists =
        transaction.RunSqlStatementReturningOneValue(
            "SELECT EXISTS (SELECT 1 FROM information_schema.tables "
            "WHERE table_schema = 'public' "
            "AND table_name = 'photo_support_tables')");
    if (photoTableExists == "t") {
        TableHelpers::PhotoSupportTables photoSupportHelper(databaseHelper_);
        KeyValueTableArray allPhotoTables =
            photoSupportHelper.GetAllPhotoSupportTables(transaction);
        for (const auto& row : allPhotoTables) {
            photoSupportedTables.insert(row.at(
                static_cast<std::string>(DbSchema::kPhotoSupportTablesTableName)));
        }
    }

    databaseMetadata["nested_tables"] = GenerateNestedTablesArrayMetadata(
        nestedTables, stringSetAllowedTables);
    databaseMetadata["root_tables"] = GenerateRootTablesArrayMetadata(
        rootTables, stringSetAllowedTables);
    AdminMetadataCache adminMetadataCache = LoadAdminMetadataCache(
        transaction,
        adminColumnFriendlyNames,
        adminColumnDataInfo,
        adminEnumValues,
        adminColumnEnums);
    databaseMetadata["tables"] = GenerateTableArrayMetadata(
        transaction,
        databaseInfo,
        adminTableFriendlyNames,
        adminMetadataCache,
        stringSetAllowedTables,
        photoSupportedTables);

    // Display templates for FK picker -- only for tables this caller may read,
    // like every other part of this response. A picker can't fetch rows from
    // any other table anyway (get_fk_options checks the same list).
    Json::JsonObject displayTemplatesJson;
    for (const auto& [tableName, templateStr] : displayTemplates) {
        if (SetContains(stringSetAllowedTables, tableName)) {
            displayTemplatesJson[tableName] = templateStr;
        }
    }
    databaseMetadata["display_templates"] =
        Json::Value(std::move(displayTemplatesJson));
    databaseMetadata["fk_picker_preload_threshold"] =
        static_cast<int64_t>(fkPickerPreloadThreshold);

    return databaseMetadata;
}


