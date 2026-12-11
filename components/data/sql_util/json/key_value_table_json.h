#pragma once

#include "sql_util/database_common.h"
#include "util/json_value.h"

namespace SqlUtil {

// Convert a KeyValueTable to a JSON object.
// A value written as a plain integer ("42", "-7", "0") becomes an int64_t;
// every other value stays a string, including digits with leading zeros
// ("02134", "007") and "-0", whose characters would not survive as a number.
Json::Value KeyValueTableToJson(const KeyValueTable& table);

// Convert a KeyValueTableArray to a JSON array of objects.
Json::Value KeyValueTableArrayToJson(const KeyValueTableArray& tableArray);

}  // namespace SqlUtil
