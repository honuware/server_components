#include "sql_util/database_access/column_list_cache.h"

#include <cctype>

std::optional<KeyValueTableArray> ColumnListCache::Find(std::string_view tableName) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = columnsByTable_.find(tableName);
    if (it == columnsByTable_.end()) {
        return std::nullopt;
    }
    return it->second;
}

void ColumnListCache::Store(std::string_view tableName, KeyValueTableArray rows) {
    std::lock_guard<std::mutex> lock(mutex_);
    columnsByTable_[std::string(tableName)] = std::move(rows);
}

void ColumnListCache::Clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    columnsByTable_.clear();
}

std::size_t ColumnListCache::Size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return columnsByTable_.size();
}

bool ColumnListCache::MayChangeColumns(std::string_view sqlStatement) {
    std::size_t at = 0;
    const std::size_t size = sqlStatement.size();
    // Skip spaces and comments ahead of the first word.
    while (at < size) {
        unsigned char c = static_cast<unsigned char>(sqlStatement[at]);
        if (std::isspace(c)) {
            ++at;
        } else if (sqlStatement.substr(at, 2) == "--") {
            std::size_t end = sqlStatement.find('\n', at);
            at = end == std::string_view::npos ? size : end + 1;
        } else if (sqlStatement.substr(at, 2) == "/*") {
            std::size_t end = sqlStatement.find("*/", at + 2);
            at = end == std::string_view::npos ? size : end + 2;
        } else {
            break;
        }
    }
    std::string word;
    while (at < size &&
           std::isalpha(static_cast<unsigned char>(sqlStatement[at]))) {
        word += static_cast<char>(
            std::toupper(static_cast<unsigned char>(sqlStatement[at])));
        ++at;
    }
    return word == "CREATE" || word == "ALTER" || word == "DROP" || word == "DO";
}
