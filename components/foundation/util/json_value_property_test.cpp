// Property-based tests (RapidCheck) for Json::Value: what ToString writes,
// FromText reads back as the same value. The generator builds nested arrays
// and objects of every kind of leaf, with extra weight on the strings that
// have caught the codebase before: all-digit strings with leading zeros
// ("0002"), "-0", control characters, quotes and backslashes.

#include "json_value.h"

#include <cmath>
#include <cstdint>
#include <string>

#include <gtest/gtest.h>
#include <rapidcheck/gtest.h>

namespace {

rc::Gen<std::string> GenDigitString() {
    return rc::gen::map(
        rc::gen::tuple(rc::gen::inRange(0, 4), rc::gen::inRange<int64_t>(0, 1000000)),
        [](const std::tuple<int, int64_t>& parts) {
            return std::string(static_cast<size_t>(std::get<0>(parts)), '0') +
                std::to_string(std::get<1>(parts));
        });
}

rc::Gen<std::string> GenTrickyString() {
    return rc::gen::weightedOneOf<std::string>({
        { 4, rc::gen::arbitrary<std::string>() },
        { 3, GenDigitString() },
        { 1, rc::gen::element<std::string>("-0", "0", "", "1e5", "0x10", "true", "null",
                 "\"", "\\", "\\u0041", "\n\t\r\b\f", std::string(1, '\x01'), "\xc3\xa9") },
    });
}

rc::Gen<double> GenFiniteDouble() {
    return rc::gen::suchThat(rc::gen::arbitrary<double>(),
        [](double d) { return std::isfinite(d); });
}

rc::Gen<Json::Value> GenLeaf() {
    return rc::gen::oneOf(
        rc::gen::just(Json::Value(nullptr)),
        rc::gen::map(rc::gen::arbitrary<bool>(), [](bool b) { return Json::Value(b); }),
        rc::gen::map(rc::gen::arbitrary<int64_t>(), [](int64_t i) { return Json::Value(i); }),
        rc::gen::map(GenFiniteDouble(), [](double d) { return Json::Value(d); }),
        rc::gen::map(GenTrickyString(), [](std::string s) { return Json::Value(std::move(s)); }));
}

rc::Gen<Json::Value> GenValue(int depth) {
    if (depth == 0) {
        return GenLeaf();
    }
    const rc::Gen<Json::Value> child = GenValue(depth - 1);
    return rc::gen::weightedOneOf<Json::Value>({
        { 3, GenLeaf() },
        { 1, rc::gen::map(rc::gen::container<Json::JsonArray>(child),
                 [](Json::JsonArray a) { return Json::Value(std::move(a)); }) },
        { 1, rc::gen::map(rc::gen::container<Json::JsonObject>(GenTrickyString(), child),
                 [](Json::JsonObject o) { return Json::Value(std::move(o)); }) },
    });
}

// What a value reads back as. A double with no fraction small enough to print
// without an exponent ("3", "-0") is written exactly like an integer, so JSON
// can't tell it apart from one and it comes back as an int64. Every other
// value comes back exactly as it was.
Json::Value ExpectedAfterRoundTrip(const Json::Value& value) {
    if (value.Is<double>()) {
        const double d = value.Get<double>();
        if (std::trunc(d) == d && std::fabs(d) < 1e17) {
            return Json::Value(static_cast<int64_t>(d));
        }
        return value;
    }
    if (value.IsArray()) {
        Json::JsonArray out;
        for (const auto& element : value.GetArray()) {
            out.push_back(ExpectedAfterRoundTrip(element));
        }
        return Json::Value(std::move(out));
    }
    if (value.HasChildren()) {
        Json::JsonObject out;
        for (const auto& [key, child] : value.Get<Json::JsonObject>()) {
            out.emplace(key, ExpectedAfterRoundTrip(child));
        }
        return Json::Value(std::move(out));
    }
    return value;
}

}  // namespace

RC_GTEST_PROP(JsonValuePropertyTest, ToStringThenFromTextGivesTheSameValue, ()) {
    const Json::Value value = *GenValue(3);
    const std::string text = value.ToString();
    const Json::Value back = Json::Value::FromText(text);
    RC_ASSERT(back.ToString() == ExpectedAfterRoundTrip(value).ToString());
    RC_ASSERT(back == ExpectedAfterRoundTrip(value));
    // And writing it again gives the same text: the second trip is exact.
    RC_ASSERT(Json::Value::FromText(back.ToString()) == back);
}

// A string is never turned into a number on the way through, however much it
// looks like one: "0002" stays "0002", not 2.
RC_GTEST_PROP(JsonValuePropertyTest, StringsThatLookLikeNumbersStayStrings, ()) {
    const std::string text = *GenTrickyString();
    const Json::Value back = Json::Value::FromText(Json::Value(text).ToString());
    RC_ASSERT(back.Is<std::string>());
    RC_ASSERT(back.Get<std::string>() == text);
}
