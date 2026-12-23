#include "business_logic/video/text_rules.h"

#include <algorithm>

namespace Video {

namespace {

// Refuses a sequence that is cut short or longer than its character needs,
// anything past U+10FFFF, and a surrogate, which is what the JSON parser makes of
// each half of an escaped emoji.
bool IsUtf8(std::string_view text) {
    const auto byteAt = [&](size_t at) { return static_cast<unsigned char>(text[at]); };
    size_t length = 0;
    for (size_t at = 0; at < text.size(); at += length) {
        const unsigned char lead = byteAt(at);
        if (lead < 0x80) {
            length = 1;
            continue;
        }
        if (lead < 0xC2 || lead > 0xF4) {
            return false;
        }
        length = lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
        if (text.size() - at < length) {
            return false;
        }
        for (size_t next = at + 1; next < at + length; ++next) {
            if ((byteAt(next) & 0xC0) != 0x80) {
                return false;
            }
        }
        const unsigned char second = byteAt(at + 1);
        if ((lead == 0xE0 && second < 0xA0) || (lead == 0xED && second > 0x9F)
            || (lead == 0xF0 && second < 0x90) || (lead == 0xF4 && second > 0x8F)) {
            return false;
        }
    }
    return true;
}

}  // namespace

TextProblem CheckText(std::string_view text, size_t maxCharacters, LineBreaks lineBreaks) {
    // Every byte but the ones that continue a character.
    const auto characters = std::count_if(text.begin(), text.end(), [](char c) {
        return (static_cast<unsigned char>(c) & 0xC0) != 0x80;
    });
    if (static_cast<size_t>(characters) > maxCharacters) {
        return TextProblem::TooLong;
    }
    const bool hasControl = std::any_of(text.begin(), text.end(), [&](char c) {
        const unsigned char byte = static_cast<unsigned char>(c);
        if (byte >= 0x20 && byte != 0x7f) {
            return false;
        }
        return lineBreaks == LineBreaks::Refused || (c != '\t' && c != '\r' && c != '\n');
    });
    return hasControl || !IsUtf8(text) ? TextProblem::BadCharacter : TextProblem::None;
}

std::string Trimmed(std::string_view text) {
    constexpr std::string_view kSpace = " \t\r\n";
    const size_t first = text.find_first_not_of(kSpace);
    return first == std::string_view::npos
        ? std::string()
        : std::string(text.substr(first, text.find_last_not_of(kSpace) - first + 1));
}

}  // namespace Video
