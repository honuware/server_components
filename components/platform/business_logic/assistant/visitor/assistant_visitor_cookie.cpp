#include "business_logic/assistant/visitor/assistant_visitor_cookie.h"

#include <algorithm>

#include <boost/asio/ip/address_v6.hpp>
#include <boost/system/error_code.hpp>
#include <sodium.h>

#include "business_logic/auth/auth_helper.h"
#include "business_logic/auth/id_token_verifier.h"
#include "util/secrets/secret_keys.h"

namespace Assistant {

namespace {

constexpr size_t kKeyBytes = 32;

std::string RandomText(size_t byteCount) {
    const Blob bytes = Auth::AuthHelper().RandomBytes(byteCount);
    std::string raw;
    for (const std::byte byte : bytes) raw += static_cast<char>(byte);
    return Auth::Base64UrlEncode(raw);
}

// `use` keeps a signature on one kind of text from passing for another's.
std::string Sign(std::string_view signingKey, std::string_view use, std::string_view text) {
    unsigned char key[crypto_auth_hmacsha256_KEYBYTES];
    crypto_generichash(key, sizeof(key),
        reinterpret_cast<const unsigned char*>(signingKey.data()), signingKey.size(), nullptr, 0);
    const std::string signedText = std::string(use) + ":" + std::string(text);
    unsigned char mac[crypto_auth_hmacsha256_BYTES];
    crypto_auth_hmacsha256(mac, reinterpret_cast<const unsigned char*>(signedText.data()),
        signedText.size(), key);
    return Auth::Base64UrlEncode(
        std::string_view(reinterpret_cast<const char*>(mac), sizeof(mac)));
}

// The network an address is on.
std::string Network(std::string_view address) {
    if (address.find(':') == std::string_view::npos) return std::string(address);
    boost::system::error_code error;
    const auto v6 = boost::asio::ip::make_address_v6(std::string(address), error);
    if (error) return std::string(address);
    auto bytes = v6.to_bytes();
    if (v6.is_v4_mapped()) {
        // The same visitor as on plain IPv4.
        std::string v4;
        for (size_t i = 12; i < bytes.size(); ++i) {
            v4 += (v4.empty() ? "" : ".") + std::to_string(bytes[i]);
        }
        return v4;
    }
    std::fill(bytes.begin() + 8, bytes.end(), static_cast<unsigned char>(0));
    return boost::asio::ip::address_v6(bytes).to_string();
}

}  // namespace

std::string LoadVisitorSigningKey(
    Transaction& transaction, Secrets::SecretsHelper& secrets) {
    std::string key = secrets.LookupSecret(transaction, Secrets::kAssistantVisitorKey);
    if (!key.empty()) return key;
    // Two first visitors at once must end up with the same key.
    transaction.RunSqlStatementReturningOneValue(
        "SELECT pg_advisory_xact_lock(hashtextextended('assistant_visitor_key', 0))::text");
    key = secrets.LookupSecret(transaction, Secrets::kAssistantVisitorKey);
    if (key.empty()) {
        key = RandomText(kKeyBytes);
        secrets.AddSecret(transaction, Secrets::kAssistantVisitorKey, key);
    }
    return key;
}

std::string NewVisitorKey() {
    return RandomText(kKeyBytes);
}

std::string MakeVisitorCookie(std::string_view signingKey, std::string_view visitorKey) {
    return std::string(visitorKey) + "." + Sign(signingKey, "visitor", visitorKey);
}

std::optional<std::string> ReadVisitorCookie(
    std::string_view signingKey, std::string_view cookie) {
    const size_t dot = cookie.find('.');
    if (dot == 0 || dot == std::string_view::npos) return std::nullopt;
    const std::string_view visitorKey = cookie.substr(0, dot);
    if (!Auth::AuthHelper::ConstantTimeEqual(
            cookie.substr(dot + 1), Sign(signingKey, "visitor", visitorKey))) {
        return std::nullopt;
    }
    return std::string(visitorKey);
}

std::string VisitorAddressKey(std::string_view signingKey, std::string_view address) {
    return Sign(signingKey, "address", Network(address));
}

}  // namespace Assistant
