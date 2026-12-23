#include "util/aws/aws_signature.h"

#include <sodium.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <stdexcept>

#include <date/date.h>

namespace Aws {

namespace {

constexpr std::string_view kAlgorithm = "AWS4-HMAC-SHA256";
constexpr std::string_view kTerminator = "aws4_request";

using Digest = std::array<unsigned char, crypto_auth_hmacsha256_BYTES>;

void StartSodium() {
    if (sodium_init() < 0) {
        throw std::runtime_error("AWS request signing: libsodium failed to start");
    }
}

std::string Hex(const unsigned char* bytes, size_t length) {
    std::string hex(length * 2 + 1, '\0');
    sodium_bin2hex(hex.data(), hex.size(), bytes, length);
    hex.pop_back();
    return hex;
}

Digest HmacSha256(const unsigned char* key, size_t keyLength, std::string_view text) {
    // The streaming interface takes a key of any length; the one-shot
    // crypto_auth_hmacsha256 insists on exactly 32 bytes.
    crypto_auth_hmacsha256_state state;
    crypto_auth_hmacsha256_init(&state, key, keyLength);
    crypto_auth_hmacsha256_update(
        &state, reinterpret_cast<const unsigned char*>(text.data()), text.size());
    Digest digest;
    crypto_auth_hmacsha256_final(&state, digest.data());
    return digest;
}

Digest HmacSha256(const Digest& key, std::string_view text) {
    return HmacSha256(key.data(), key.size(), text);
}

char LowerAscii(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), LowerAscii);
    return text;
}

bool IsUnreserved(unsigned char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')
        || c == '-' || c == '.' || c == '_' || c == '~';
}

std::string UriEncode(std::string_view text) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string encoded;
    for (unsigned char c : text) {
        if (IsUnreserved(c)) {
            encoded += static_cast<char>(c);
        } else {
            encoded += '%';
            encoded += kHex[c >> 4];
            encoded += kHex[c & 0x0F];
        }
    }
    return encoded;
}

int HexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string UriDecode(std::string_view text) {
    std::string decoded;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size()
            && HexDigit(text[i + 1]) >= 0 && HexDigit(text[i + 2]) >= 0) {
            decoded += static_cast<char>(HexDigit(text[i + 1]) * 16 + HexDigit(text[i + 2]));
            i += 2;
        } else {
            decoded += text[i];
        }
    }
    return decoded;
}

struct UrlParts {
    std::string_view host;  // with its port, when the url gives one
    std::string_view path;
    std::string_view query;
};

UrlParts SplitUrl(std::string_view url) {
    const size_t scheme = url.find("://");
    if (scheme == std::string_view::npos) {
        throw std::invalid_argument("AWS request signing: the url has no scheme");
    }
    std::string_view rest = url.substr(scheme + 3);
    rest = rest.substr(0, rest.find('#'));
    UrlParts parts;
    const size_t question = rest.find('?');
    if (question != std::string_view::npos) {
        parts.query = rest.substr(question + 1);
        rest = rest.substr(0, question);
    }
    const size_t slash = rest.find('/');
    parts.host = rest.substr(0, slash);
    if (slash != std::string_view::npos) {
        parts.path = rest.substr(slash);
    }
    if (parts.host.empty()) {
        throw std::invalid_argument("AWS request signing: the url has no host");
    }
    return parts;
}

// Drops empty and "." segments, resolves "..", and encodes what's left. A path
// already percent-encoded on the wire is encoded again, as every service but S3
// expects.
std::string CanonicalPath(std::string_view path) {
    std::vector<std::string_view> segments;
    bool endsInFolder = false;
    size_t start = 0;
    while (start <= path.size()) {
        const size_t slash = std::min(path.find('/', start), path.size());
        const std::string_view segment = path.substr(start, slash - start);
        endsInFolder = segment.empty() || segment == "." || segment == "..";
        if (segment == "..") {
            if (!segments.empty()) segments.pop_back();
        } else if (!endsInFolder) {
            segments.push_back(segment);
        }
        start = slash + 1;
    }
    std::string canonical;
    for (std::string_view segment : segments) {
        canonical += '/';
        canonical += UriEncode(segment);
    }
    if (canonical.empty() || endsInFolder) {
        canonical += '/';
    }
    return canonical;
}

std::string CanonicalQuery(std::string_view query) {
    std::vector<std::pair<std::string, std::string>> parameters;
    size_t start = 0;
    while (start < query.size()) {
        const size_t ampersand = std::min(query.find('&', start), query.size());
        const std::string_view parameter = query.substr(start, ampersand - start);
        if (!parameter.empty()) {
            const size_t equals = std::min(parameter.find('='), parameter.size());
            const std::string_view value =
                equals < parameter.size() ? parameter.substr(equals + 1) : std::string_view();
            // Decoded first, so a query encoded on the wire isn't encoded twice.
            parameters.emplace_back(
                UriEncode(UriDecode(parameter.substr(0, equals))), UriEncode(UriDecode(value)));
        }
        start = ampersand + 1;
    }
    // By encoded name, then encoded value, in byte order.
    std::sort(parameters.begin(), parameters.end());
    std::string canonical;
    for (const auto& [name, value] : parameters) {
        if (!canonical.empty()) canonical += '&';
        canonical += name + "=" + value;
    }
    return canonical;
}

// Trims the ends and turns each run of whitespace inside into one space.
std::string CanonicalHeaderValue(std::string_view value) {
    std::string canonical;
    bool pendingSpace = false;
    for (char c : value) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            pendingSpace = !canonical.empty();
        } else {
            if (pendingSpace) canonical += ' ';
            pendingSpace = false;
            canonical += c;
        }
    }
    return canonical;
}

// "20150830T123600Z"
std::string AmzDate(int64_t timeUs) {
    const date::sys_time<std::chrono::microseconds> time{std::chrono::microseconds(timeUs)};
    const auto day = date::floor<date::days>(time);
    const date::year_month_day ymd{day};
    const auto secondOfDay =
        std::chrono::duration_cast<std::chrono::seconds>(time - day).count();
    char text[32];
    std::snprintf(text, sizeof(text), "%04d%02u%02uT%02d%02d%02dZ",
        static_cast<int>(ymd.year()), static_cast<unsigned>(ymd.month()),
        static_cast<unsigned>(ymd.day()), static_cast<int>(secondOfDay / 3600),
        static_cast<int>(secondOfDay / 60 % 60), static_cast<int>(secondOfDay % 60));
    return text;
}

}  // namespace

std::string Sha256Hex(std::string_view data) {
    StartSodium();
    unsigned char digest[crypto_hash_sha256_BYTES];
    crypto_hash_sha256(
        digest, reinterpret_cast<const unsigned char*>(data.data()), data.size());
    return Hex(digest, sizeof(digest));
}

SigningResult SignRequest(const SigningInput& input, const Credentials& credentials) {
    StartSodium();
    const UrlParts url = SplitUrl(input.url);
    const std::string amzDate = AmzDate(input.timeUs);
    const std::string day = amzDate.substr(0, 8);

    SigningResult result;
    result.headers["x-amz-date"] = amzDate;
    if (!credentials.sessionToken.empty()) {
        result.headers["x-amz-security-token"] = credentials.sessionToken;
    }

    // std::map keeps the names in the byte order the canonical form wants.
    std::map<std::string, std::string> signedHeaders;
    for (const auto& [name, value] : input.headers) {
        const auto [entry, isNew] =
            signedHeaders.emplace(Lower(name), CanonicalHeaderValue(value));
        if (!isNew) {
            entry->second += "," + CanonicalHeaderValue(value);
        }
    }
    signedHeaders.emplace("host", std::string(url.host));
    for (const auto& [name, value] : result.headers) {
        signedHeaders[name] = CanonicalHeaderValue(value);
    }

    std::string headerLines;
    std::string headerNames;
    for (const auto& [name, value] : signedHeaders) {
        headerLines += name + ":" + value + "\n";
        if (!headerNames.empty()) headerNames += ';';
        headerNames += name;
    }

    result.canonicalRequest = input.method + "\n" + CanonicalPath(url.path) + "\n"
        + CanonicalQuery(url.query) + "\n" + headerLines + "\n" + headerNames + "\n"
        + Sha256Hex(input.body);

    const std::string scope = day + "/" + input.region + "/" + input.service + "/"
        + std::string(kTerminator);
    result.stringToSign = std::string(kAlgorithm) + "\n" + amzDate + "\n" + scope + "\n"
        + Sha256Hex(result.canonicalRequest);

    std::string secret = "AWS4" + credentials.secretAccessKey;
    Digest key = HmacSha256(
        reinterpret_cast<const unsigned char*>(secret.data()), secret.size(), day);
    key = HmacSha256(key, input.region);
    key = HmacSha256(key, input.service);
    key = HmacSha256(key, kTerminator);
    const Digest signature = HmacSha256(key, result.stringToSign);
    sodium_memzero(secret.data(), secret.size());
    sodium_memzero(key.data(), key.size());

    result.signature = Hex(signature.data(), signature.size());
    result.headers["Authorization"] = std::string(kAlgorithm) + " Credential="
        + credentials.accessKeyId + "/" + scope + ", SignedHeaders=" + headerNames
        + ", Signature=" + result.signature;
    return result;
}

}  // namespace Aws
