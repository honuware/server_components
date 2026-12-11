// Property-based tests (RapidCheck) for util/types: FormatString and the
// query-value encoding. Each RC_GTEST_PROP runs its property over generated
// cases (100 by default; RC_PARAMS="max_success=2000" for more) and, when one
// fails, shrinks it to a small counterexample it prints.

#include "types.h"

#include <cctype>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <rapidcheck/gtest.h>

#include <crow/query_string.h>

namespace {

// A placeholder key as templates write them: lower case and underscores.
rc::Gen<std::string> GenKey() {
    return rc::gen::nonEmpty(rc::gen::container<std::string>(
        rc::gen::element('a', 'b', 'c', 'd', 'e', 'x', 'y', 'z', '_')));
}

// Text with no braces, so it can't open or close a placeholder.
rc::Gen<std::string> GenTextWithoutBraces() {
    return rc::gen::map(rc::gen::arbitrary<std::string>(), [](std::string text) {
        std::string out;
        for (char c : text) {
            if (c != '{' && c != '}') {
                out.push_back(c);
            }
        }
        return out;
    });
}

std::string Placeholder(const std::string& key) {
    return "{" + key + "}";
}

}  // namespace

// Text without a placeholder comes back unchanged, whatever the table holds.
RC_GTEST_PROP(TypesPropertyTest, FormatStringLeavesTextWithoutPlaceholdersAlone, ()) {
    const std::string format = *GenTextWithoutBraces();
    const auto keys = *rc::gen::container<std::vector<std::string>>(GenKey());
    KeyValueTable table;
    for (const std::string& key : keys) {
        table[key] = *rc::gen::arbitrary<std::string>();
    }
    RC_ASSERT(FormatString(format, table) == format);
}

// A template made of plain text and placeholders becomes the text with each
// placeholder's value in its place; a placeholder the table doesn't name stays
// as it was written.
RC_GTEST_PROP(TypesPropertyTest, FormatStringReplacesEachKnownPlaceholder, ()) {
    const auto keys = *rc::gen::nonEmpty(rc::gen::container<std::vector<std::string>>(GenKey()));
    KeyValueTable table;
    for (const std::string& key : keys) {
        // Values without braces: a value holding "{other_key}" is expanded
        // again when other_key sorts after its own key (see the 6d.1 notes).
        table[key] = *GenTextWithoutBraces();
    }
    const int parts = *rc::gen::inRange(1, 12);
    std::string format;
    std::string expected;
    for (int i = 0; i < parts; ++i) {
        const std::string text = *GenTextWithoutBraces();
        format += text;
        expected += text;
        if (*rc::gen::arbitrary<bool>()) {
            const std::string key = *rc::gen::elementOf(keys);
            format += Placeholder(key);
            expected += table[key];
        } else {
            // "unknown" can't be a generated key: GenKey has no 'n', 'o' or 'k'.
            format += Placeholder("unknown");
            expected += Placeholder("unknown");
        }
    }
    RC_ASSERT(FormatString(format, table) == expected);
}

// A value that holds its own placeholder is inserted once, not again and again.
RC_GTEST_PROP(TypesPropertyTest, FormatStringInsertsSelfReferenceOnce, ()) {
    const std::string key = *GenKey();
    const std::string before = *GenTextWithoutBraces();
    const std::string after = *GenTextWithoutBraces();
    const std::string value = before + Placeholder(key) + after;
    KeyValueTable table{ { key, value } };
    RC_ASSERT(FormatString(Placeholder(key), table) == value);
}

// The query-value encoding round-trips through both decoders the server uses:
// URLDecode, and Crow's own query parsing (what an endpoint reads from
// req.url_params). Crow hands values back as C strings, so a value holding a
// NUL byte would be cut short there; the generator makes none.
RC_GTEST_PROP(TypesPropertyTest, QueryValueEncodingRoundTrips, (const std::string& value)) {
    const std::string encoded = URLEncodeQueryValue(value);
    for (char c : encoded) {
        const unsigned char u = static_cast<unsigned char>(c);
        RC_ASSERT((std::isalnum(u) != 0) || c == '-' || c == '.' || c == '_' || c == '~' || c == '%');
    }
    RC_ASSERT(URLDecode(encoded) == value);

    crow::query_string query("/path?first=" + encoded + "&second=x");
    const char* first = query.get("first");
    RC_ASSERT(first != nullptr);
    RC_ASSERT(std::string(first) == value);
    const char* second = query.get("second");
    RC_ASSERT(second != nullptr);
    RC_ASSERT(std::string(second) == "x");
}
