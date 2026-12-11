#include "fuzz/fuzz_targets.h"

#include <cstdio>
#include <cstdlib>
#include <exception>
#include <sstream>
#include <string>
#include <utility>

#include <crow/http_request.h>
#include <crow/http_response.h>
#include <crow/middlewares/cookie_parser.h>
#include <crow/query_string.h>

#include "endpoints/csrf_guard.h"
#include "util/json_value.h"
#include "util/types.h"

namespace Fuzz {
namespace {

// A broken check: say which, then abort so libFuzzer (or the test) stops
// and keeps the input.
[[noreturn]] void Fail(const char* what) {
    std::fprintf(stderr, "fuzz check failed: %s\n", what);
    std::abort();
}

// Splits at the first '\n': the part before, and the part after (empty when
// there is no '\n').
std::pair<std::string_view, std::string_view> SplitFirstLine(std::string_view input) {
    const size_t newline = input.find('\n');
    if (newline == std::string_view::npos) {
        return { input, std::string_view() };
    }
    return { input.substr(0, newline), input.substr(newline + 1) };
}

}  // namespace

void FuzzJson(std::string_view input) {
    Json::Value value;
    try {
        value = Json::Value::FromText(input);
    } catch (const std::exception&) {
        return;  // not JSON: refusing it is the right answer
    }
    // What the server writes, it must read back. The first trip may change a
    // value's kind (1.0 is written "1" and reads back as an integer); from
    // then on the trip is exact.
    Json::Value once;
    Json::Value twice;
    try {
        once = Json::Value::FromText(value.ToString());
        twice = Json::Value::FromText(once.ToString());
    } catch (const std::exception&) {
        Fail("Json::Value::ToString wrote text FromText can't read");
    }
    if (!(once == twice)) {
        Fail("Json::Value changed on its second round trip");
    }
}

void FuzzCookies(std::string_view input) {
    const auto [cookieHeader, tokenHeader] = SplitFirstLine(input);

    crow::request request;
    request.method = crow::HTTPMethod::Post;
    request.url = "/api/fuzz";
    request.raw_url = "/api/fuzz";
    request.headers.emplace("Cookie", std::string(cookieHeader));
    if (!tokenHeader.empty()) {
        request.headers.emplace("X-CSRF-Token", std::string(tokenHeader));
    }

    crow::CookieParser parser;
    crow::CookieParser::context cookies;
    crow::response parserResponse;
    parser.before_handle(request, parserResponse, cookies);
    for (const auto& [name, value] : cookies.jar) {
        if (cookies.get_cookie(name) != value) {
            Fail("CookieParser jar lookup disagrees with its contents");
        }
    }

    Endpoints::CsrfGuard guard;
    Endpoints::CsrfGuard::context guardContext;
    crow::response guardResponse;
    guard.before_handle(request, guardResponse, guardContext);
    // The guard lets a state-changing request through only when the token
    // header is set and the same text is in the cookie header.
    const bool accepted = guardResponse.code != 403;
    if (accepted && (tokenHeader.empty() || cookieHeader.find(tokenHeader) == std::string_view::npos)) {
        Fail("CsrfGuard accepted a token the cookie header doesn't carry");
    }
}

void FuzzQueryString(std::string_view input) {
    const std::string url = "/path?" + std::string(input);
    crow::query_string query(url);
    for (const std::string& key : query.keys()) {
        (void)query.get(key);
        (void)query.get_list(key);
        (void)query.get_list(key, false);
        (void)query.get_dict(key);
    }
    std::ostringstream printed;
    printed << query;

    try {
        (void)URLDecode(input);
    } catch (const std::exception&) {
        // Malformed percent-encoding: refusing it is the right answer.
    }

    // Encoding any bytes and decoding them gives the bytes back.
    const std::string encoded = URLEncodeQueryValue(input);
    std::string decoded;
    try {
        decoded = URLDecode(encoded);
    } catch (const std::exception&) {
        Fail("URLDecode refused what URLEncodeQueryValue wrote");
    }
    if (decoded != input) {
        Fail("URLEncodeQueryValue then URLDecode changed the value");
    }
    // And Crow reads the encoded value back the same, up to the first NUL
    // (it hands values back as C strings).
    crow::query_string single("/path?v=" + encoded);
    const char* value = single.get("v");
    const std::string_view expected = input.substr(0, input.find('\0'));
    if (expected.empty()) {
        return;  // "v=" with no value: Crow may report it as missing
    }
    if (value == nullptr || std::string_view(value) != expected) {
        Fail("crow::query_string read an encoded value back differently");
    }
}

void FuzzFormatString(std::string_view input) {
    const auto [format, tableText] = SplitFirstLine(input);
    KeyValueTable table;
    std::string_view rest = tableText;
    while (!rest.empty()) {
        auto [line, after] = SplitFirstLine(rest);
        const size_t equals = line.find('=');
        if (equals != std::string_view::npos) {
            table[std::string(line.substr(0, equals))] = std::string(line.substr(equals + 1));
        }
        rest = after;
    }
    const std::string result = FormatString(format, table);
    if (table.empty() && result != format) {
        Fail("FormatString changed a template with an empty table");
    }
}

}  // namespace Fuzz
