#pragma once

#include <cstddef>
#include <string>
#include <string_view>

// Checks for text that somebody typed and the database will keep.
namespace Video {

enum class TextProblem {
    None,
    TooLong,
    // Not UTF-8, or a control character: Postgres refuses the first and a NUL,
    // and no other control character belongs in a title.
    BadCharacter,
};

enum class LineBreaks { Allowed, Refused };

// `maxCharacters` counts characters, not bytes. With LineBreaks::Allowed a tab
// is allowed too.
TextProblem CheckText(std::string_view text, size_t maxCharacters, LineBreaks lineBreaks);

// Without the spaces, tabs and line breaks around it.
std::string Trimmed(std::string_view text);

}  // namespace Video
