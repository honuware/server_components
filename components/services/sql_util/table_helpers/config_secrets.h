#pragma once

#include <string_view>
#include <vector>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

class ConfigSecrets
{
public:
    ConfigSecrets(DatabaseHelper databaseHelper);
    ConfigSecrets(const ConfigSecrets&) = default;
    ConfigSecrets& operator=(const ConfigSecrets&) = default;
    ~ConfigSecrets() = default;

    void AddSecret(
        Transaction& transaction, 
        std::string_view name, 
        std::string_view value);
    std::string LookupSecret(Transaction& transaction, std::string_view name);

    // Beta feedback 9.2 — the stored values for every name, in one query.
    // Every name is in the answer; one with no row maps to "". A name may not
    // contain a newline (the names travel newline-separated); one that does
    // is answered "" without being looked up.
    KeyValueTable LookupSecrets(
        Transaction& transaction, const std::vector<std::string_view>& names);

    // The same, but a name with no row is left out, so that it can be told from
    // one whose stored value is empty.
    KeyValueTable LookupStoredSecrets(
        Transaction& transaction, const std::vector<std::string_view>& names);

private:
    DatabaseHelper databaseHelper_;
};

} // namespace TableHelpers

