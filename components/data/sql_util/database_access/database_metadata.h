#pragma once

#include "transaction.h"
#include "sql_util/schema/database_info.h"

namespace DbMeta {

    // List all the databases
    StringArray ListDatabases(Transaction& transaction);

    // List all the non system tables
    StringArray ListTables(Transaction& transaction);

    // List all system views
    StringArray ListViews(Transaction& transaction);

    struct DatabaseColumnInfo {
        std::string columnName;
        int ordinalPosition;
        std::string dataType;
        int numericPrecision;
        std::string udtName;
        bool primaryKey;
        bool unique;

        bool operator==(const DatabaseColumnInfo& rhs) const;
    };
    using DatabaseColumnInfoArray = std::vector<DatabaseColumnInfo>;

    // Convert DatabaseColumnInfo to DatabaseTypes
    DatabaseTypes DatabaseTypesFromDatabaseColumnInfo(
        const DatabaseColumnInfo& databaseColumnInfo);

    // List all of the columns for a specific table
    DatabaseColumnInfoArray ListColumns(
        Transaction& transaction, std::string_view tableName);

    // Get primary key for table
    std::string GetPrimaryKey(
        Transaction& transaction, std::string_view tableName);

    // List all tables that reference this table via a foreign key
    StringArray ListChildTables(
        Transaction& transaction, std::string_view parentTableName);

    // List all parent tables referenced by the given child as a foriegn key
    StringArray ListParentTables(
        Transaction& transaction, std::string_view childTableName);

    // Returns list of root tables
    StringArray ListRootTables(Transaction& transaction);

    // Given a parent / child table pair, return the names of the
    // foreign key columns in the parent and child.
    void GetParentChildForeignKeyColumns(
        Transaction& transaction,
        std::string_view parentTableName, std::string_view childTableName,
        std::string& parentColumnName, std::string& childColumnName);

    // Returns true if the foreign key column in the child table is nullable
    bool IsForeignKeyNullable(
        Transaction& transaction,
        std::string_view tableName,
        std::string_view columnName);

    // Take an array of DatabaseColumnInfo and return a StringArray
    StringArray StringArrayFromDatabaseColumnInfoArray(
        const DatabaseColumnInfoArray& databaseColumnInfoArray);

    // Constructs DatabaseInfo from the metadata of the database
    DbSchema::DatabaseInfo DatabaseInfoFromDatabase(
        Transaction& transaction,
        std::string_view databaseName,
        const StringArray& allowedTables);

    // A column, in some table, that holds a foreign key.
    struct ForeignKeyColumn {
        std::string tableName;
        std::string columnName;

        bool operator==(const ForeignKeyColumn& rhs) const {
            return tableName == rhs.tableName && columnName == rhs.columnName;
        }
    };

    // Every column, in any table (the parent's own included), whose
    // single-column foreign key points at parentTable.parentColumn, in table
    // then column order. Read from the database's own catalog, so a table added
    // later is listed without anyone having to remember it (Phase 12 of the
    // VAMP parity plan: merging two people).
    std::vector<ForeignKeyColumn> ListForeignKeyColumnsReferencing(
        Transaction& transaction,
        std::string_view parentTable,
        std::string_view parentColumn);

    // One unique index of a table, the primary key's included.
    struct UniqueIndexInfo {
        // The columns it is made of, in index order. An expression in the
        // index has no column, so it adds none.
        StringArray columns;
        // False when the index has a WHERE clause or an expression: it then
        // holds only for some rows, or for something other than the columns
        // themselves, so equal column values don't tell whether two rows clash.
        bool plain = true;
        // The index's WHERE clause as the database prints it (column names
        // unqualified), or empty when it has none. Two rows can clash under
        // the index only when both satisfy it.
        std::string predicate;
        // True when the index has an expression among its keys. Its clash
        // can't be put in terms of the columns, with or without a predicate.
        bool hasExpression = false;
    };

    // Every unique index of the table.
    std::vector<UniqueIndexInfo> ListUniqueIndexes(
        Transaction& transaction,
        std::string_view tableName);

    // List all multi-column unique constraints for a table
    DbSchema::TableUniqueValuesArray ListTableUniqueValuesArrayForTable(
        Transaction& transaction,
        std::string_view tableName);

}  // namespace DbMeta