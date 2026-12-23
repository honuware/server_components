#include "video_address.h"

#include <algorithm>
#include <optional>

namespace Util {

namespace {

// Longer than any real address, and short enough for every browser.
constexpr size_t kMaxAddressLength = 2048;

bool IsDigit(char c) { return c >= '0' && c <= '9'; }

bool IsLetterOrDigit(char c) {
    return IsDigit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool IsHexDigit(char c) {
    return IsDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

// ASCII only, whatever the server's locale.
std::string Lower(std::string_view text) {
    std::string lower(text);
    for (char& c : lower) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return lower;
}

std::string_view Trim(std::string_view text) {
    constexpr std::string_view kSpace = " \t\r\n\f\v";
    const size_t first = text.find_first_not_of(kSpace);
    if (first == std::string_view::npos) {
        return {};
    }
    return text.substr(first, text.find_last_not_of(kSpace) - first + 1);
}

struct ParsedAddress {
    std::string host;      // lower case
    std::string port;      // empty for 443
    std::string path;      // starts with '/'
    std::string query;     // without its '?'
    std::string fragment;  // without its '#'
};

bool IsHost(std::string_view host) {
    if (host.empty() || host.size() > 253) {
        return false;
    }
    size_t labelLength = 0;
    for (char c : host) {
        if (c == '.') {
            if (labelLength == 0) {
                return false;
            }
            labelLength = 0;
        } else if (IsLetterOrDigit(c) || c == '-') {
            ++labelLength;
        } else {
            return false;
        }
    }
    return labelLength > 0;
}

// "." and "..", also when percent-encoded, which browsers resolve too.
bool HasDotSegment(std::string_view path) {
    size_t start = 0;
    while (start <= path.size()) {
        const size_t end = std::min(path.find('/', start), path.size());
        std::string segment = Lower(path.substr(start, end - start));
        for (size_t at = segment.find("%2e"); at != std::string::npos; at = segment.find("%2e")) {
            segment.replace(at, 3, ".");
        }
        if (segment == "." || segment == "..") {
            return true;
        }
        start = end + 1;
    }
    return false;
}

std::optional<ParsedAddress> ParseHttps(std::string_view address) {
    constexpr std::string_view kScheme = "https://";
    if (address.size() > kMaxAddressLength
        || Lower(address.substr(0, kScheme.size())) != kScheme) {
        return std::nullopt;
    }
    for (char c : address) {
        const unsigned char byte = static_cast<unsigned char>(c);
        if (byte < 0x20 || byte == 0x7f || c == '\\') {
            return std::nullopt;
        }
    }
    std::string_view rest = address.substr(kScheme.size());

    ParsedAddress parsed;
    const size_t authorityEnd = std::min(rest.find_first_of("/?#"), rest.size());
    std::string_view authority = rest.substr(0, authorityEnd);
    rest.remove_prefix(authorityEnd);

    const size_t colon = authority.find(':');
    if (colon != std::string_view::npos) {
        const std::string_view port = authority.substr(colon + 1);
        if (port.empty() || port.size() > 5 || !std::all_of(port.begin(), port.end(), IsDigit)) {
            return std::nullopt;
        }
        const int number = std::stoi(std::string(port));
        if (number < 1 || number > 65535) {
            return std::nullopt;
        }
        parsed.port = number == 443 ? "" : std::to_string(number);
        authority = authority.substr(0, colon);
    }
    // This is also what refuses a user name: '@' is in no host.
    if (!IsHost(authority)) {
        return std::nullopt;
    }
    parsed.host = Lower(authority);

    const size_t hash = rest.find('#');
    if (hash != std::string_view::npos) {
        parsed.fragment = rest.substr(hash + 1);
        rest = rest.substr(0, hash);
    }
    const size_t question = rest.find('?');
    if (question != std::string_view::npos) {
        parsed.query = rest.substr(question + 1);
        rest = rest.substr(0, question);
    }
    parsed.path = rest.empty() ? "/" : std::string(rest);
    if (HasDotSegment(parsed.path)) {
        return std::nullopt;
    }
    return parsed;
}

// Percent-encodes everything an address may not hold as it is: quotes, angle
// brackets, spaces, non-ASCII bytes, and a '%' that starts no escape. An escape
// already there is kept, so encoding twice changes nothing.
std::string Encode(std::string_view text) {
    constexpr std::string_view kKept = "-._~!$&()*+,;=:@/?";
    constexpr std::string_view kHex = "0123456789ABCDEF";
    std::string encoded;
    encoded.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        const bool isEscape = c == '%' && i + 2 < text.size()
            && IsHexDigit(text[i + 1]) && IsHexDigit(text[i + 2]);
        if (IsLetterOrDigit(c) || isEscape || kKept.find(c) != std::string_view::npos) {
            encoded += c;
        } else {
            const unsigned char byte = static_cast<unsigned char>(c);
            encoded += '%';
            encoded += kHex[byte >> 4];
            encoded += kHex[byte & 0x0f];
        }
    }
    return encoded;
}

std::string_view FirstSegment(std::string_view path) {
    return path.substr(0, path.find('/'));
}

std::string_view QueryValue(std::string_view query, std::string_view name) {
    while (!query.empty()) {
        const size_t end = std::min(query.find('&'), query.size());
        const std::string_view pair = query.substr(0, end);
        const size_t equals = pair.find('=');
        if (equals != std::string_view::npos && pair.substr(0, equals) == name) {
            return pair.substr(equals + 1);
        }
        query.remove_prefix(std::min(end + 1, query.size()));
    }
    return {};
}

// What stands where a YouTube link keeps its ID, or empty when the address isn't
// a link to a YouTube video. Not checked yet.
std::string_view YouTubeIdFrom(const ParsedAddress& address) {
    std::string_view host = address.host;
    if (host.substr(0, 4) == "www.") {
        host.remove_prefix(4);
    }
    const std::string_view path = address.path;
    if (host == "youtu.be") {
        return FirstSegment(path.substr(1));
    }
    if (host != "youtube.com" && host != "m.youtube.com" && host != "youtube-nocookie.com") {
        return {};
    }
    if (path == "/watch") {
        return QueryValue(address.query, "v");
    }
    // /embed/ is also what our own pages produce, so saving a video again
    // accepts it.
    for (std::string_view prefix : { "/shorts/", "/embed/", "/v/" }) {
        if (path.substr(0, prefix.size()) == prefix) {
            return FirstSegment(path.substr(prefix.size()));
        }
    }
    return {};
}

std::string_view MimeTypeFor(std::string_view path) {
    const size_t dot = path.rfind('.');
    if (dot == std::string_view::npos) {
        return {};
    }
    const std::string extension = Lower(path.substr(dot + 1));
    if (extension == "mp4") return "video/mp4";
    if (extension == "webm") return "video/webm";
    if (extension == "ogg" || extension == "ogv") return "video/ogg";
    return {};
}

}  // namespace

bool IsYouTubeVideoId(std::string_view id) {
    // Eleven characters in practice. A range, so that a longer ID one day
    // doesn't break every video already saved.
    return id.size() >= 6 && id.size() <= 20
        && std::all_of(id.begin(), id.end(), [](char c) {
               return IsLetterOrDigit(c) || c == '-' || c == '_';
           });
}

VideoAddress ParseVideoAddress(std::string_view pasted) {
    const std::optional<ParsedAddress> parsed = ParseHttps(Trim(pasted));
    if (!parsed.has_value()) {
        return {};
    }

    const std::string_view youtubeId = YouTubeIdFrom(*parsed);
    if (!youtubeId.empty()) {
        if (!IsYouTubeVideoId(youtubeId)) {
            return {};
        }
        VideoAddress address;
        address.kind = VideoAddress::Kind::YouTube;
        address.youtubeId = youtubeId;
        return address;
    }

    const std::string_view mimeType = MimeTypeFor(parsed->path);
    if (mimeType.empty()) {
        return {};
    }
    VideoAddress address;
    address.kind = VideoAddress::Kind::File;
    address.mimeType = mimeType;
    address.url = "https://" + parsed->host
        + (parsed->port.empty() ? "" : ":" + parsed->port)
        + Encode(parsed->path)
        + (parsed->query.empty() ? "" : "?" + Encode(parsed->query))
        + (parsed->fragment.empty() ? "" : "#" + Encode(parsed->fragment));
    // Encoding makes an address longer, and what is stored must parse again.
    return address.url.size() <= kMaxAddressLength ? address : VideoAddress();
}

}  // namespace Util
