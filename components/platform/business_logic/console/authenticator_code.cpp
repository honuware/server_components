#include "authenticator_code.h"

#include <climits>
#include <stdexcept>

#include <openssl/evp.h>
#include <openssl/hmac.h>

#include "business_logic/auth/auth_helper.h"

namespace Console {
namespace {

constexpr std::string_view kBase32Alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";

// Everything but RFC 3986's unreserved characters as %XX.
std::string PercentEncoded(std::string_view text) {
    constexpr std::string_view kHex = "0123456789ABCDEF";
    std::string encoded;
    for (const char c : text) {
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' || c == '~';
        if (plain) {
            encoded += c;
            continue;
        }
        const auto byte = static_cast<unsigned char>(c);
        encoded += '%';
        encoded += kHex[byte >> 4];
        encoded += kHex[byte & 0x0F];
    }
    return encoded;
}

}  // namespace

int64_t StepAt(int64_t nowUs) {
    return nowUs / 1'000'000 / kStepSeconds;
}

std::string AuthenticatorCode(std::string_view key, int64_t step, int digits) {
    if (digits < 6 || digits > 8 || key.size() > static_cast<size_t>(INT_MAX)) {
        throw std::invalid_argument("AuthenticatorCode - 6 to 8 digits");
    }
    unsigned char message[8];
    for (int i = 7; i >= 0; --i) {
        message[i] = static_cast<unsigned char>(step & 0xFF);
        step >>= 8;
    }
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int length = 0;
    if (HMAC(EVP_sha1(), key.data(), static_cast<int>(key.size()),
            message, sizeof(message), digest, &length) == nullptr || length != 20) {
        throw std::runtime_error("AuthenticatorCode - the code could not be made");
    }
    // RFC 4226 5.3: the last half-byte says which four bytes to take.
    const int offset = digest[length - 1] & 0x0F;
    uint32_t number = (static_cast<uint32_t>(digest[offset] & 0x7F) << 24) |
        (static_cast<uint32_t>(digest[offset + 1]) << 16) |
        (static_cast<uint32_t>(digest[offset + 2]) << 8) |
        static_cast<uint32_t>(digest[offset + 3]);
    std::string code(static_cast<size_t>(digits), '0');
    for (auto digit = code.rbegin(); digit != code.rend(); ++digit) {
        *digit = static_cast<char>('0' + number % 10);
        number /= 10;
    }
    return code;
}

std::optional<int64_t> MatchingStep(
    std::string_view key, std::string_view code, int64_t nowStep, int64_t lastUsedStep) {
    std::optional<int64_t> matching;
    for (int64_t step = nowStep - 1; step <= nowStep + 1; ++step) {
        const bool right = Auth::AuthHelper::ConstantTimeEqual(AuthenticatorCode(key, step), code);
        if (right && step > lastUsedStep && !matching) matching = step;
    }
    return matching;
}

std::string Base32(std::string_view bytes) {
    std::string text;
    uint32_t buffer = 0;
    int bits = 0;
    for (const char c : bytes) {
        buffer = (buffer << 8) | static_cast<unsigned char>(c);
        bits += 8;
        while (bits >= 5) {
            bits -= 5;
            text += kBase32Alphabet[(buffer >> bits) & 0x1F];
        }
    }
    if (bits > 0) text += kBase32Alphabet[(buffer << (5 - bits)) & 0x1F];
    return text;
}

std::optional<std::string> FromBase32(std::string_view text) {
    std::string bytes;
    uint32_t buffer = 0;
    int bits = 0;
    for (const char c : text) {
        const size_t value = kBase32Alphabet.find(c);
        if (value == std::string_view::npos) return std::nullopt;
        buffer = (buffer << 5) | static_cast<uint32_t>(value);
        bits += 5;
        if (bits >= 8) {
            bits -= 8;
            bytes += static_cast<char>((buffer >> bits) & 0xFF);
        }
    }
    return bytes;
}

std::string AuthenticatorAddress(
    std::string_view base32Key, std::string_view account, std::string_view issuer) {
    const std::string name = PercentEncoded(issuer);
    return "otpauth://totp/" + name + ":" + PercentEncoded(account) +
        "?secret=" + std::string(base32Key) + "&issuer=" + name +
        "&algorithm=SHA1&digits=6&period=30";
}

}  // namespace Console
