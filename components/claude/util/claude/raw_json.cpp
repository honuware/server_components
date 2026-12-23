#include "util/claude/raw_json.h"

#include <cstdint>

#include "util/json_value.h"

namespace Claude {

namespace {

constexpr size_t kNone = std::string_view::npos;

size_t SkipSpace(std::string_view text, size_t at) {
    while (at < text.size()
        && (text[at] == ' ' || text[at] == '\t' || text[at] == '\r' || text[at] == '\n')) {
        ++at;
    }
    return at;
}

// Past the closing quote of the string that starts at `at`.
size_t SkipString(std::string_view text, size_t at) {
    for (++at; at < text.size(); ++at) {
        if (text[at] == '\\') {
            ++at;
        } else if (text[at] == '"') {
            return at + 1;
        }
    }
    return kNone;
}

// Past the end of the value that starts at `at`; kNone when it never ends.
size_t SkipValue(std::string_view text, size_t at) {
    if (at >= text.size()) return kNone;
    if (text[at] == '"') return SkipString(text, at);
    if (text[at] != '{' && text[at] != '[') {
        const size_t start = at;
        while (at < text.size() && std::string_view(",]} \t\r\n").find(text[at]) == kNone) ++at;
        return at > start ? at : kNone;
    }
    size_t depth = 0;
    while (at < text.size()) {
        const char c = text[at];
        if (c == '"') {
            at = SkipString(text, at);
            if (at == kNone) return kNone;
            continue;
        }
        if (c == '{' || c == '[') ++depth;
        if ((c == '}' || c == ']') && --depth == 0) return at + 1;
        ++at;
    }
    return kNone;
}

void AppendUtf8(std::string& out, uint32_t code) {
    if (code < 0x80) {
        out += static_cast<char>(code);
    } else if (code < 0x800) {
        out += static_cast<char>(0xC0 | (code >> 6));
        out += static_cast<char>(0x80 | (code & 0x3F));
    } else if (code < 0x10000) {
        out += static_cast<char>(0xE0 | (code >> 12));
        out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (code & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (code >> 18));
        out += static_cast<char>(0x80 | ((code >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (code & 0x3F));
    }
}

// The four hex digits at `at`.
std::optional<uint32_t> ReadHex4(std::string_view text, size_t at) {
    if (at + 4 > text.size()) return std::nullopt;
    uint32_t code = 0;
    for (size_t i = at; i < at + 4; ++i) {
        const char c = text[i];
        code *= 16;
        if (c >= '0' && c <= '9') code += static_cast<uint32_t>(c - '0');
        else if (c >= 'a' && c <= 'f') code += static_cast<uint32_t>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') code += static_cast<uint32_t>(c - 'A' + 10);
        else return std::nullopt;
    }
    return code;
}

}  // namespace

bool IsJson(std::string_view text) {
    const size_t start = SkipSpace(text, 0);
    const size_t end = SkipValue(text, start);
    // The scan finds where one value ends; the parser says whether it's a good
    // one. Both are needed: the parser stops at a NUL and ignores what follows.
    if (end == kNone || SkipSpace(text, end) != text.size()) return false;
    try {
        Json::Value::FromText(text);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

std::optional<std::string_view> RawMember(std::string_view object, std::string_view key) {
    size_t at = SkipSpace(object, 0);
    if (at >= object.size() || object[at] != '{') return std::nullopt;
    at = SkipSpace(object, at + 1);
    while (at < object.size() && object[at] == '"') {
        const size_t keyEnd = SkipString(object, at);
        if (keyEnd == kNone) return std::nullopt;
        const std::string_view name = object.substr(at + 1, keyEnd - at - 2);
        at = SkipSpace(object, keyEnd);
        if (at >= object.size() || object[at] != ':') return std::nullopt;
        at = SkipSpace(object, at + 1);
        const size_t end = SkipValue(object, at);
        if (end == kNone) return std::nullopt;
        if (name == key) return object.substr(at, end - at);
        at = SkipSpace(object, end);
        if (at >= object.size() || object[at] != ',') return std::nullopt;
        at = SkipSpace(object, at + 1);
    }
    return std::nullopt;
}

std::optional<std::vector<std::string_view>> RawElements(std::string_view array) {
    size_t at = SkipSpace(array, 0);
    if (at >= array.size() || array[at] != '[') return std::nullopt;
    std::vector<std::string_view> elements;
    at = SkipSpace(array, at + 1);
    if (at < array.size() && array[at] == ']') return elements;
    while (at < array.size()) {
        const size_t end = SkipValue(array, at);
        if (end == kNone) return std::nullopt;
        elements.push_back(array.substr(at, end - at));
        at = SkipSpace(array, end);
        if (at < array.size() && array[at] == ']') return elements;
        if (at >= array.size() || array[at] != ',') return std::nullopt;
        at = SkipSpace(array, at + 1);
    }
    return std::nullopt;
}

std::optional<std::string> StringFromJson(std::string_view json) {
    if (json.size() < 2 || json.front() != '"' || SkipString(json, 0) != json.size()) {
        return std::nullopt;
    }
    json = json.substr(1, json.size() - 2);
    constexpr uint32_t kReplacement = 0xFFFD;
    std::string text;
    for (size_t i = 0; i < json.size(); ++i) {
        if (json[i] != '\\') {
            text += json[i];
            continue;
        }
        const char escape = json[++i];
        switch (escape) {
        case 'b': text += '\b'; break;
        case 'f': text += '\f'; break;
        case 'n': text += '\n'; break;
        case 'r': text += '\r'; break;
        case 't': text += '\t'; break;
        case 'u': {
            std::optional<uint32_t> code = ReadHex4(json, i + 1);
            if (!code) return std::nullopt;
            i += 4;
            if (*code >= 0xD800 && *code < 0xDC00) {
                std::optional<uint32_t> low;
                if (json.substr(i + 1, 2) == "\\u") low = ReadHex4(json, i + 3);
                if (low && *low >= 0xDC00 && *low < 0xE000) {
                    code = 0x10000 + ((*code - 0xD800) << 10) + (*low - 0xDC00);
                    i += 6;
                } else {
                    code = kReplacement;
                }
            } else if ((*code >= 0xDC00 && *code < 0xE000) || *code == 0) {
                // PostgreSQL takes no NUL in a text column either.
                code = kReplacement;
            }
            AppendUtf8(text, *code);
            break;
        }
        default: text += escape; break;  // \" \\ \/
        }
    }
    return text;
}

std::string JsonString(std::string_view text) {
    std::string json;
    Json::detail::append_escaped_json_string(json, text);
    return json;
}

}  // namespace Claude
