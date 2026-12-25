#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace Console {

// The codes an authenticator app shows (RFC 6238 over RFC 4226): HMAC-SHA-1 of the
// 30-second step, which is what every such app does by default.

inline constexpr int64_t kStepSeconds = 30;
inline constexpr int kCodeDigits = 6;

// Which step a moment is in.
int64_t StepAt(int64_t nowUs);

// The code of a step for a key of raw bytes, with its leading zeros. `digits` is
// 6 for us; the RFC's own test values have 8.
std::string AuthenticatorCode(std::string_view key, int64_t step, int digits = kCodeDigits);

// The step `code` is right for: this one, or one either side for a clock that is
// a little out. Steps up to `lastUsedStep` don't count, so a code works once.
std::optional<int64_t> MatchingStep(
    std::string_view key, std::string_view code, int64_t nowStep, int64_t lastUsedStep);

// RFC 4648 base32 in capitals, without padding: how a key is typed into an app.
std::string Base32(std::string_view bytes);
// The bytes; std::nullopt for text that isn't that.
std::optional<std::string> FromBase32(std::string_view text);

// The otpauth:// address a QR code holds. `issuer` is what the app calls the site.
std::string AuthenticatorAddress(
    std::string_view base32Key, std::string_view account, std::string_view issuer);

}  // namespace Console
