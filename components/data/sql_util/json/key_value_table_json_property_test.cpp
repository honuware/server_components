// Property-based test (RapidCheck) for KeyValueTableToJson: every value comes
// out either as the very same string or as a number that prints back as that
// string. Nothing is lost on the way to the client, a ZIP "02134" included.

#include "key_value_table_json.h"

#include <string>

#include <gtest/gtest.h>
#include <rapidcheck/gtest.h>

namespace {

rc::Gen<std::string> GenColumnValue() {
    return rc::gen::weightedOneOf<std::string>({
        { 3, rc::gen::arbitrary<std::string>() },
        { 3, rc::gen::map(rc::gen::arbitrary<int64_t>(),
                 [](int64_t i) { return std::to_string(i); }) },
        { 2, rc::gen::map(
                 rc::gen::tuple(rc::gen::element<std::string>("", "-", "0", "00", "-0"),
                     rc::gen::inRange<int64_t>(0, 100000)),
                 [](const std::tuple<std::string, int64_t>& parts) {
                     return std::get<0>(parts) + std::to_string(std::get<1>(parts));
                 }) },
        { 1, rc::gen::element<std::string>("0", "-0", "-", "99999999999999999999",
                 "-9223372036854775808", "9223372036854775807", "9223372036854775808",
                 "+5", " 5", "5 ", "1e3", "1.0") },
    });
}

}  // namespace

namespace SqlUtil {

RC_GTEST_PROP(KeyValueTableJsonPropertyTest, EveryValueSurvivesAsWritten, ()) {
    const auto table = *rc::gen::container<KeyValueTable>(
        rc::gen::arbitrary<std::string>(), GenColumnValue());
    const Json::Value json = KeyValueTableToJson(table);
    RC_ASSERT(json.HasChildren());
    RC_ASSERT(json.GetChildren().size() == table.size());
    for (const auto& [key, value] : table) {
        const Json::Value& out = json[key];
        if (out.Is<int64_t>()) {
            RC_ASSERT(std::to_string(out.Get<int64_t>()) == value);
        } else {
            RC_ASSERT(out.Is<std::string>());
            RC_ASSERT(out.Get<std::string>() == value);
        }
    }
    // And through the text the endpoint sends, the client gets the same.
    RC_ASSERT(Json::Value::FromText(json.ToString()) == json);
}

}  // namespace SqlUtil
