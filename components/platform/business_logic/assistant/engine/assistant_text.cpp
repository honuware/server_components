#include "business_logic/assistant/engine/assistant_text.h"

#include <algorithm>

namespace Assistant {

namespace {

// Every byte of a UTF-8 character but its first looks like 10xxxxxx.
bool StartsCharacter(char c) {
    return (static_cast<unsigned char>(c) & 0xC0) != 0x80;
}

}  // namespace

std::size_t CharacterCount(std::string_view text) {
    return static_cast<std::size_t>(std::count_if(text.begin(), text.end(), StartsCharacter));
}

std::string FirstCharacters(std::string_view text, std::size_t most) {
    std::size_t count = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (StartsCharacter(text[i]) && ++count > most) return std::string(text.substr(0, i));
    }
    return std::string(text);
}

std::string LastCharacters(std::string_view text, std::size_t most) {
    std::size_t start = text.size();
    for (std::size_t i = text.size(); i > 0 && most > 0; --i) {
        if (!StartsCharacter(text[i - 1])) continue;
        start = i - 1;
        --most;
    }
    return std::string(text.substr(start));
}

bool IsBlank(std::string_view text) {
    return text.find_first_not_of(" \t\r\n") == std::string_view::npos;
}

}  // namespace Assistant
