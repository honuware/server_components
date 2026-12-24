#include "business_logic/live/relay_credentials.h"

#include <climits>
#include <stdexcept>

#include <openssl/evp.h>
#include <openssl/hmac.h>

namespace Live {

std::string HmacSha1Base64(std::string_view key, std::string_view message) {
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int length = 0;
    if (key.size() > static_cast<size_t>(INT_MAX)
        || HMAC(EVP_sha1(), key.data(), static_cast<int>(key.size()),
               reinterpret_cast<const unsigned char*>(message.data()), message.size(),
               digest, &length) == nullptr) {
        throw std::runtime_error("HmacSha1Base64 - the signature could not be made");
    }
    // Four characters for every three bytes, and the NUL that EVP_EncodeBlock adds.
    unsigned char encoded[4 * ((EVP_MAX_MD_SIZE + 2) / 3) + 1];
    const int written = EVP_EncodeBlock(encoded, digest, static_cast<int>(length));
    return std::string(reinterpret_cast<const char*>(encoded), static_cast<size_t>(written));
}

RelayCredentials MakeRelayCredentials(
    std::string_view sharedSecret, std::string_view who, int64_t nowUs, int64_t lifetimeSeconds) {
    RelayCredentials credentials;
    credentials.username =
        std::to_string(nowUs / 1000000 + lifetimeSeconds) + ":" + std::string(who);
    credentials.credential = HmacSha1Base64(sharedSecret, credentials.username);
    return credentials;
}

}  // namespace Live
