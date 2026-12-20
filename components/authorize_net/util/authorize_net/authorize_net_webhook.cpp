#include "authorize_net_webhook.h"

#include <sodium.h>

#include <algorithm>
#include <cctype>
#include <vector>

namespace AuthorizeNet {

namespace {

std::string HmacSha512Hex(const unsigned char* key, size_t keyLength, std::string_view payload) {
    if (sodium_init() < 0) {
        return {};
    }
    // The streaming interface takes a key of any length.
    crypto_auth_hmacsha512_state state;
    crypto_auth_hmacsha512_init(&state, key, keyLength);
    crypto_auth_hmacsha512_update(
        &state, reinterpret_cast<const unsigned char*>(payload.data()), payload.size());
    unsigned char digest[crypto_auth_hmacsha512_BYTES];
    crypto_auth_hmacsha512_final(&state, digest);

    char hex[crypto_auth_hmacsha512_BYTES * 2 + 1];
    sodium_bin2hex(hex, sizeof(hex), digest, sizeof(digest));
    return std::string(hex);
}

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

std::string Upper(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
        [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return text;
}

// The key's bytes, when the key is hex; empty otherwise.
std::vector<unsigned char> HexDecodedKey(std::string_view key) {
    std::vector<unsigned char> bytes(key.size() / 2 + 1);
    size_t length = 0;
    if (key.empty() || key.size() % 2 != 0 ||
        sodium_hex2bin(bytes.data(), bytes.size(), key.data(), key.size(), nullptr, &length,
            nullptr) != 0) {
        return {};
    }
    bytes.resize(length);
    return bytes;
}

bool ConstantTimeEquals(const std::string& a, const std::string& b) {
    return a.size() == b.size() && sodium_memcmp(a.data(), b.data(), a.size()) == 0;
}

}  // namespace

std::string MakeSignatureHeader(std::string_view payload, std::string_view signatureKey) {
    return "sha512=" + Upper(HmacSha512Hex(
        reinterpret_cast<const unsigned char*>(signatureKey.data()), signatureKey.size(), payload));
}

WebhookVerdict VerifyWebhookSignature(
    std::string_view payload, std::string_view signatureHeader, std::string_view signatureKey) {
    if (signatureHeader.empty()) return WebhookVerdict::MissingHeader;
    // No key configured must never mean "anything verifies".
    if (signatureKey.empty()) return WebhookVerdict::SignatureMismatch;

    constexpr std::string_view kPrefix = "sha512=";
    if (signatureHeader.size() <= kPrefix.size() ||
        Lower(std::string(signatureHeader.substr(0, kPrefix.size()))) != kPrefix) {
        return WebhookVerdict::MalformedHeader;
    }
    const std::string received = Lower(std::string(signatureHeader.substr(kPrefix.size())));

    const std::string asText = Lower(HmacSha512Hex(
        reinterpret_cast<const unsigned char*>(signatureKey.data()), signatureKey.size(), payload));
    if (asText.empty()) return WebhookVerdict::SignatureMismatch;
    bool matched = ConstantTimeEquals(received, asText);

    // Both are always worked out, so the answer doesn't show which one matched.
    std::vector<unsigned char> decoded = HexDecodedKey(signatureKey);
    if (!decoded.empty()) {
        const std::string asBytes = Lower(HmacSha512Hex(decoded.data(), decoded.size(), payload));
        matched = ConstantTimeEquals(received, asBytes) || matched;
    }
    return matched ? WebhookVerdict::Valid : WebhookVerdict::SignatureMismatch;
}

std::optional<WebhookEvent> ParseWebhookEvent(std::string_view body) {
    try {
        Json::Value json = Json::Value::FromText(body);
        const Json::Value* child = nullptr;
        WebhookEvent event;
        if (!json.HasChild("notificationId", &child) || !child->Is<std::string>()) return std::nullopt;
        event.notificationId = child->Get<std::string>();
        if (!json.HasChild("eventType", &child) || !child->Is<std::string>()) return std::nullopt;
        event.eventType = child->Get<std::string>();
        if (event.notificationId.empty() || event.eventType.empty()) return std::nullopt;
        if (json.HasChild("eventDate", &child) && child->Is<std::string>()) {
            event.eventDate = child->Get<std::string>();
        }
        if (json.HasChild("webhookId", &child) && child->Is<std::string>()) {
            event.webhookId = child->Get<std::string>();
        }
        if (json.HasChild("payload", &child)) {
            event.payload = *child;
        }
        return event;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

}  // namespace AuthorizeNet
