#include "sql_util/database_access/database_util.h"

#include <algorithm>
#include <filesystem>
#include <boost/algorithm/string.hpp>

#include "util/file_util.h"

namespace DbUtil {

    std::string GenerateSelectStatementFromTableAndInfo(
        std::string_view tableName,
        const DbMeta::DatabaseColumnInfoArray& databaseColumnInfoArray) {
        std::string ret = "SELECT ";

        StringArray columnNames = StringArrayFromDatabaseColumnInfoArray(
            databaseColumnInfoArray);
        ret += StringArrayToCommaSeparatedString(columnNames);
        ret += " FROM ";
        ret += tableName;

        return ret;
    }

    std::string PrimaryDatabaseMessage(std::string_view what) {
        std::string message(what);
        // libpq starts the message with its severity ("ERROR:", then spaces).
        constexpr std::string_view kSeverity = "ERROR:";
        if (message.compare(0, kSeverity.size(), kSeverity) == 0) {
            message.erase(0, kSeverity.size());
        }
        // Each extra field starts its own line; the message is what comes
        // before the first of them.
        constexpr std::string_view kFieldPrefixes[] = {
            "DETAIL:", "HINT:", "QUERY:", "CONTEXT:", "LINE "};
        size_t end = message.size();
        for (std::string_view prefix : kFieldPrefixes) {
            size_t at = 0;
            while ((at = message.find('\n', at)) != std::string::npos) {
                ++at;
                if (message.compare(at, prefix.size(), prefix) == 0) {
                    end = std::min(end, at);
                    break;
                }
            }
        }
        message.resize(end);
        boost::algorithm::trim(message);
        return message;
    }

    void ClearDatabase(Transaction& transactionNoDatabase, std::string_view databaseName) {
        // Databases can't be dropped inside a transaction.
        std::string dropDatabase = "DROP DATABASE IF EXISTS " + std::string(databaseName);
        transactionNoDatabase.RunSqlStatement(dropDatabase);
    }

    void MakeDatabase(Transaction& transactionNoDatabase, std::string_view databaseName) {
        // Databases can't be created inside a transaction.
        std::string dropDatabase = "CREATE DATABASE " + std::string(databaseName);
        transactionNoDatabase.RunSqlStatement(dropDatabase);
    }

    void RemoveAndCreateDatabase(
        Transaction& transactionNoDatabase,
        std::string_view databaseName) {
        ClearDatabase(transactionNoDatabase, databaseName);
        MakeDatabase(transactionNoDatabase, databaseName);
    }

    void RunSqlFile(Transaction& transaction, std::string_view basePath, std::string_view filePath) {
        std::filesystem::path pathToFile(basePath);
        pathToFile += filePath;
        std::string sql = ReadFile(pathToFile.string());
        std::string transactionDescription = "Running SQL: " + pathToFile.string();
        transaction.RunSqlStatement(sql);
    }

}  // namespace DbUtil