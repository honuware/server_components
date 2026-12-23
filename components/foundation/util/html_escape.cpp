#include "html_escape.h"

#include <algorithm>

std::string EscapeHtml(std::string_view text) {
    std::string escaped;
    escaped.reserve(text.size());
    for (char c : text) {
        switch (c) {
            case '&': escaped += "&amp;"; break;
            case '<': escaped += "&lt;"; break;
            case '>': escaped += "&gt;"; break;
            case '"': escaped += "&quot;"; break;
            case '\'': escaped += "&#39;"; break;
            default: escaped += c; break;
        }
    }
    return escaped;
}

std::string FormatHtml(
    std::string_view format,
    const KeyValueTable& keyValueTable,
    const StringViewArray& rawKeys /* = {} */) {
    std::string result;
    result.reserve(format.size());
    size_t pos = 0;
    while (pos < format.size()) {
        const size_t open = format.find('{', pos);
        if (open == std::string_view::npos) {
            break;
        }
        result += format.substr(pos, open - pos);
        const size_t close = format.find('}', open);
        if (close == std::string_view::npos) {
            pos = open;
            break;
        }
        const std::string_view key = format.substr(open + 1, close - open - 1);
        const auto found = keyValueTable.find(std::string(key));
        if (found == keyValueTable.end()) {
            // Not a placeholder: a CSS rule's brace, say, which may have one
            // inside it. Keep the brace and look again just after it.
            result += '{';
            pos = open + 1;
            continue;
        }
        const bool isRaw =
            std::find(rawKeys.begin(), rawKeys.end(), key) != rawKeys.end();
        result += isRaw ? found->second : EscapeHtml(found->second);
        pos = close + 1;
    }
    result += format.substr(pos);
    return result;
}
