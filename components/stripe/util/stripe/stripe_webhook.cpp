#include "stripe_webhook.h"

#include <sodium.h>

#include <vector>

namespace Stripe {

namespace {

std::string HmacSha256Hex(std::string_view secret, std::string_view signedText) {
    if (sodium_init() < 0) {
        return {};
    }
    // The streaming interface takes a key of any length; the one-shot
    // crypto_auth_hmacsha256 insists on exactly 32 bytes.
    crypto_auth_hmacsha256_state state;
    crypto_auth_hmacsha256_init(
        &state, reinterpret_cast<const unsigned char*>(secret.data()), secret.size());
    crypto_auth_hmacsha256_update(
        &state, reinterpret_cast<const unsigned char*>(signedText.data()), signedText.size());
    unsigned char digest[crypto_auth_hmacsha256_BYTES];
    crypto_auth_hmacsha256_final(&state, digest);

    char hex[crypto_auth_hmacsha256_BYTES * 2 + 1];
    sodium_bin2hex(hex, sizeof(hex), digest, sizeof(digest));
    return std::string(hex);
}

struct ParsedHeader {
    bool hasTimestamp = false;
    int64_t timestamp = 0;
    std::vector<std::string> signatures;
    bool malformed = false;
};

ParsedHeader ParseHeader(std::string_view header) {
    ParsedHeader parsed;
    size_t start = 0;
    while (start <= header.size()) {
        size_t comma = header.find(',', start);
        std::string_view part = header.substr(
            start, comma == std::string_view::npos ? std::string_view::npos : comma - start);
        size_t equals = part.find('=');
        if (equals == std::string_view::npos) {
            parsed.malformed = true;
        } else {
            std::string_view name = part.substr(0, equals);
            std::string_view value = part.substr(equals + 1);
            if (name == "t") {
                int64_t timestamp = 0;
                bool digits = !value.empty() && value.size() <= 15;
                for (char c : value) {
                    if (c < '0' || c > '9') digits = false;
                    else timestamp = timestamp * 10 + (c - '0');
                }
                if (digits) {
                    parsed.hasTimestamp = true;
                    parsed.timestamp = timestamp;
                } else {
                    parsed.malformed = true;
                }
            } else if (name == "v1") {
                parsed.signatures.emplace_back(value);
            }
            // v0 (Stripe's test-mode scheme) and anything newer are ignored.
        }
        if (comma == std::string_view::npos) break;
        start = comma + 1;
    }
    return parsed;
}

int64_t IntOf(const Json::Value& json, std::string_view key) {
    const Json::Value* child = nullptr;
    if (!json.HasChild(key, &child)) return 0;
    if (child->Is<int64_t>()) return child->Get<int64_t>();
    if (child->Is<double>()) return static_cast<int64_t>(child->Get<double>());
    return 0;
}

}  // namespace

std::string MakeSignatureHeader(
    std::string_view payload, std::string_view webhookSecret, int64_t timestampSeconds) {
    const std::string signedText = std::to_string(timestampSeconds) + "." + std::string(payload);
    return "t=" + std::to_string(timestampSeconds) + ",v1=" + HmacSha256Hex(webhookSecret, signedText);
}

WebhookVerdict VerifyWebhookSignature(
    std::string_view payload,
    std::string_view signatureHeader,
    std::string_view webhookSecret,
    int64_t nowSeconds,
    int64_t toleranceSeconds) {
    if (signatureHeader.empty()) return WebhookVerdict::MissingHeader;
    // No secret configured must never mean "anything verifies".
    if (webhookSecret.empty()) return WebhookVerdict::SignatureMismatch;

    ParsedHeader parsed = ParseHeader(signatureHeader);
    if (parsed.malformed || !parsed.hasTimestamp || parsed.signatures.empty()) {
        return WebhookVerdict::MalformedHeader;
    }

    const std::string signedText = std::to_string(parsed.timestamp) + "." + std::string(payload);
    const std::string expected = HmacSha256Hex(webhookSecret, signedText);
    if (expected.empty()) return WebhookVerdict::SignatureMismatch;

    bool matched = false;
    for (const std::string& candidate : parsed.signatures) {
        // Compared in constant time, so the answer doesn't leak how many
        // leading characters were right.
        if (candidate.size() == expected.size() &&
            sodium_memcmp(candidate.data(), expected.data(), expected.size()) == 0) {
            matched = true;
        }
    }
    if (!matched) return WebhookVerdict::SignatureMismatch;

    const int64_t age = nowSeconds - parsed.timestamp;
    if (age > toleranceSeconds || age < -toleranceSeconds) {
        return WebhookVerdict::TimestampOutsideTolerance;
    }
    return WebhookVerdict::Valid;
}

std::optional<WebhookEvent> ParseWebhookEvent(std::string_view body) {
    try {
        Json::Value json = Json::Value::FromText(body);
        const Json::Value* child = nullptr;
        WebhookEvent event;
        if (!json.HasChild("id", &child) || !child->Is<std::string>()) return std::nullopt;
        event.id = child->Get<std::string>();
        if (!json.HasChild("type", &child) || !child->Is<std::string>()) return std::nullopt;
        event.type = child->Get<std::string>();
        if (event.id.empty() || event.type.empty()) return std::nullopt;
        if (json.HasChild("livemode", &child) && child->Is<bool>()) {
            event.livemode = child->Get<bool>();
        }
        event.createdSeconds = IntOf(json, "created");
        const Json::Value* data = nullptr;
        if (json.HasChild("data", &data) && data->HasChild("object", &child)) {
            event.object = *child;
        }
        return event;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

}  // namespace Stripe
