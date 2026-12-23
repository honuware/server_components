#pragma once

#include <string>
#include <string_view>

#include "util/types.h"

// Escapes the five characters that matter in HTML text and attribute values
// (& < > " '). Text a person or a studio typed goes through this before it
// reaches a page or an email, so it is shown as typed and never becomes markup.
std::string EscapeHtml(std::string_view text);

// FormatString for an HTML template: every value is escaped, so a new template
// is safe without its author having to remember it. The exceptions are the keys
// in `rawKeys`, whose values are HTML (or CSS) the server built itself: table
// rows, a section, a footer, shared styles. Never name a key that holds text
// someone typed; build the piece it sits in with FormatHtml first, then pass
// that piece as raw.
//
// The template is read once, so a value holding "{another_key}" is shown as
// those characters: typed text is never read as part of the template. A
// placeholder with no value stays as it is, as in FormatString.
//
// An email's subject and plain-text body are not HTML: use FormatString there.
std::string FormatHtml(
    std::string_view format,
    const KeyValueTable& keyValueTable,
    const StringViewArray& rawKeys = {});
