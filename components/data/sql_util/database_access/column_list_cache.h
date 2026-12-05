#pragma once

#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include "sql_util/database_common.h"

// Beta feedback 9.5 — each table's column list, kept for the life of ONE
// transaction. Every DbCrud call starts by asking information_schema for its
// table's columns (DbMeta::ListColumns), the heaviest query the server runs;
// a single calendar request used to ask 276 times. A transaction now asks
// once per table.
//
// Kept per transaction, not per process: within a transaction the columns
// can change only through that transaction's own statements, and any
// statement that may change them (CREATE, ALTER, DROP, or a DO block) empties
// the cache first. A test that creates its own table, or a migration, is
// therefore read fresh.
class ColumnListCache {
public:
    ColumnListCache() = default;
    ColumnListCache(const ColumnListCache&) = delete;
    ColumnListCache& operator=(const ColumnListCache&) = delete;

    // The rows DbMeta::ListColumns read for `tableName`, if kept.
    std::optional<KeyValueTableArray> Find(std::string_view tableName) const;
    void Store(std::string_view tableName, KeyValueTableArray rows);
    void Clear();
    std::size_t Size() const;

    // True for a statement that may change a table's columns: one starting
    // (after spaces and comments) with CREATE, ALTER, DROP or DO, in any case.
    static bool MayChangeColumns(std::string_view sqlStatement);

private:
    mutable std::mutex mutex_;
    std::map<std::string, KeyValueTableArray, std::less<>> columnsByTable_;
};
