#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Claude {

// Pieces of a JSON text as they stand in it, byte for byte. Json::Value parses
// and writes again, which can change spacing, key order and number forms; a
// message sent back to Claude has to be exactly what it returned.

// True when `text` is one JSON value and nothing more.
bool IsJson(std::string_view text);

// The value of `key` in a JSON object, as it stands. std::nullopt when `object`
// isn't an object or has no such key.
std::optional<std::string_view> RawMember(std::string_view object, std::string_view key);

// Each element of a JSON array, as it stands. std::nullopt when it isn't one.
std::optional<std::vector<std::string_view>> RawElements(std::string_view array);

// The text a JSON string stands for, as UTF-8. Pairs of \u escapes (an emoji)
// come out as one character, and half a pair or \u0000 as U+FFFD, so the result
// is always text the database accepts. std::nullopt when `json` isn't a string.
std::optional<std::string> StringFromJson(std::string_view json);

// `text` as a JSON string, quotes included.
std::string JsonString(std::string_view text);

}  // namespace Claude
