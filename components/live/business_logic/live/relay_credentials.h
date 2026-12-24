#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace Live {

// A name and password for a TURN relay that expire, in the form coturn calls
// use-auth-secret (the "TURN REST API"): the relay and this server share a secret,
// the name is "<when it expires, in Unix seconds>:<who>", and the password is the
// name signed with the secret. The relay works out the same signature, so nothing
// has to be sent to it.
struct RelayCredentials {
    std::string username;
    std::string credential;
};

RelayCredentials MakeRelayCredentials(
    std::string_view sharedSecret, std::string_view who, int64_t nowUs, int64_t lifetimeSeconds);

// HMAC-SHA1 of the message, in ordinary (not URL-safe) base64. SHA-1 because that is
// what the relay's protocol asks for. Throws std::runtime_error if it can't be
// worked out, with nothing of the key in the message.
std::string HmacSha1Base64(std::string_view key, std::string_view message);

}  // namespace Live
