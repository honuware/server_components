#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace Assistant {

// Characters in UTF-8 text, so a limit means the same for every alphabet.
std::size_t CharacterCount(std::string_view text);

// The first `most` characters, never half of one.
std::string FirstCharacters(std::string_view text, std::size_t most);
// The last `most`, the same way.
std::string LastCharacters(std::string_view text, std::size_t most);

// Whether there is nothing in it to read.
bool IsBlank(std::string_view text);

}  // namespace Assistant
