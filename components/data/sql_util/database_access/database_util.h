#pragma once

#include "database_helper.h"
#include "sql_util/database_access/database_metadata.h"

namespace DbUtil {

    // Generate select statement from table name and DatabaseColumnInfoArray
    std::string GenerateSelectStatementFromTableAndInfo(
        std::string_view tableName,
        const DbMeta::DatabaseColumnInfoArray& databaseColumnInfoArray);

    // Deletes the given database
    void ClearDatabase(
        Transaction& transactionNoDatabase, std::string_view databaseName);

    // Creates the given database
    void MakeDatabase(
        Transaction& transactionNoDatabase, std::string_view databaseName);

    // Deletes the given database if it exists and then recreates it
    void RemoveAndCreateDatabase(
        Transaction& transactionNoDatabase, 
        std::string_view databaseName);

    // Appends the filePath to basePath, loads the SQL text from the file,
    // and executes it
    void RunSqlFile(
        Transaction& transaction,
        std::string_view basePath,
        std::string_view filePath);

    // The message the database's own error carries, without the lines libpq
    // adds around it. `what` is a pqxx::sql_error's what(): "ERROR:  <message>"
    // then, as the error has them, "DETAIL:", "HINT:", "QUERY:", "CONTEXT:"
    // and "LINE n:" lines (a RAISE EXCEPTION inside a function adds the
    // function's name and line under CONTEXT). Only the message is wording a
    // person can be shown. Text without the "ERROR:" prefix comes back trimmed.
    std::string PrimaryDatabaseMessage(std::string_view what);

}  // namespace DbUtil