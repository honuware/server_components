#include "business_logic/auth/form_encoding.h"

#include <exception>

#include "util/types.h"

namespace Auth {

namespace {

int HexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// "+" is a space, %XX is a byte. False for a % not followed by two hex digits.
bool DecodeComponent(std::string_view raw, std::string& out) {
    out.clear();
    for (size_t i = 0; i < raw.size(); ++i) {
        const char c = raw[i];
        if (c == '+') {
            out.push_back(' ');
        } else if (c == '%') {
            if (i + 2 >= raw.size()) {
                return false;
            }
            const int high = HexValue(raw[i + 1]);
            const int low = HexValue(raw[i + 2]);
            if (high < 0 || low < 0) {
                return false;
            }
            out.push_back(static_cast<char>(high * 16 + low));
            i += 2;
        } else {
            out.push_back(c);
        }
    }
    return true;
}

}  // namespace

std::map<std::string, std::string> ParseFormEncoded(std::string_view text) {
    std::map<std::string, std::string> result;
    if (!text.empty() && text.front() == '?') {
        text.remove_prefix(1);
    }
    while (!text.empty()) {
        const size_t ampersand = text.find('&');
        const std::string_view pair = text.substr(0, ampersand);
        text = ampersand == std::string_view::npos ? std::string_view{}
                                                  : text.substr(ampersand + 1);
        if (pair.empty()) {
            continue;
        }
        const size_t equals = pair.find('=');
        const std::string_view rawName = pair.substr(0, equals);
        const std::string_view rawValue =
            equals == std::string_view::npos ? std::string_view{} : pair.substr(equals + 1);
        std::string name;
        std::string value;
        if (!DecodeComponent(rawName, name) || !DecodeComponent(rawValue, value)) {
            continue;
        }
        result.emplace(std::move(name), std::move(value));
    }
    return result;
}

std::string BuildFormEncoded(
    const std::vector<std::pair<std::string, std::string>>& pairs) {
    std::string built;
    for (const auto& [name, value] : pairs) {
        if (!built.empty()) {
            built += '&';
        }
        built += URLEncodeQueryValue(name);
        built += '=';
        built += URLEncodeQueryValue(value);
    }
    return built;
}

}  // namespace Auth
