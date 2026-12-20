#include "business_logic/auth/id_token_verifier.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <vector>

#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>
#include <sodium.h>

#include "business_logic/auth/auth_helper.h"
#include "util/clock.h"
#include "util/json_value.h"

namespace Auth {

namespace {

constexpr long kKeysTimeoutMilliseconds = 5000;
constexpr long kKeysConnectTimeoutMilliseconds = 3000;
constexpr size_t kKeysMaxBytes = 256 * 1024;
constexpr size_t kMaxTokenBytes = 16 * 1024;

using KeyPtr = std::shared_ptr<EVP_PKEY>;

struct BigNumberDeleter {
    void operator()(BIGNUM* number) const { BN_free(number); }
};
using BigNumberPtr = std::unique_ptr<BIGNUM, BigNumberDeleter>;

// An RSA public key from the big-endian bytes of its modulus and exponent.
KeyPtr MakeRsaPublicKey(const std::string& modulus, const std::string& exponent) {
    BigNumberPtr n(BN_bin2bn(
        reinterpret_cast<const unsigned char*>(modulus.data()),
        static_cast<int>(modulus.size()), nullptr));
    BigNumberPtr e(BN_bin2bn(
        reinterpret_cast<const unsigned char*>(exponent.data()),
        static_cast<int>(exponent.size()), nullptr));
    if (!n || !e) {
        return nullptr;
    }
    OSSL_PARAM_BLD* builder = OSSL_PARAM_BLD_new();
    OSSL_PARAM* params = nullptr;
    EVP_PKEY_CTX* context = nullptr;
    EVP_PKEY* key = nullptr;
    bool ok = builder != nullptr
        && OSSL_PARAM_BLD_push_BN(builder, OSSL_PKEY_PARAM_RSA_N, n.get()) == 1
        && OSSL_PARAM_BLD_push_BN(builder, OSSL_PKEY_PARAM_RSA_E, e.get()) == 1
        && (params = OSSL_PARAM_BLD_to_param(builder)) != nullptr
        && (context = EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr)) != nullptr
        && EVP_PKEY_fromdata_init(context) == 1
        && EVP_PKEY_fromdata(context, &key, EVP_PKEY_PUBLIC_KEY, params) == 1;
    OSSL_PARAM_free(params);
    EVP_PKEY_CTX_free(context);
    OSSL_PARAM_BLD_free(builder);
    if (!ok || key == nullptr) {
        return nullptr;
    }
    return KeyPtr(key, EVP_PKEY_free);
}

bool VerifyRs256(
    EVP_PKEY* key, std::string_view signedPart, const std::string& signature) {
    EVP_MD_CTX* context = EVP_MD_CTX_new();
    if (context == nullptr) {
        return false;
    }
    bool ok = EVP_DigestVerifyInit(context, nullptr, EVP_sha256(), nullptr, key) == 1
        && EVP_DigestVerify(
               context,
               reinterpret_cast<const unsigned char*>(signature.data()),
               signature.size(),
               reinterpret_cast<const unsigned char*>(signedPart.data()),
               signedPart.size()) == 1;
    EVP_MD_CTX_free(context);
    return ok;
}

// Parses JSON text; text that isn't JSON becomes an IdTokenError, never some
// other exception, so a caller catching IdTokenError catches every bad token.
Json::Value ParseJson(std::string_view text) {
    try {
        return Json::Value::FromText(text);
    } catch (const std::exception&) {
        throw IdTokenError("not valid JSON");
    }
}

// A claim that must be a string; "" when it is missing or another type.
std::string StringClaim(const Json::Value& claims, std::string_view name) {
    const Json::Value* value = nullptr;
    if (claims.HasChild(name, &value) && value->Is<std::string>()) {
        return value->Get<std::string>();
    }
    return "";
}

// A numeric claim, as whole seconds. False when it is missing or not a number.
bool NumberClaim(const Json::Value& claims, std::string_view name, int64_t& out) {
    const Json::Value* value = nullptr;
    if (!claims.HasChild(name, &value)) {
        return false;
    }
    if (value->Is<int64_t>()) {
        out = value->Get<int64_t>();
        return true;
    }
    if (value->Is<double>()) {
        const double number = value->Get<double>();
        if (!std::isfinite(number) || number < 0 || number > 4e12) {
            return false;
        }
        out = static_cast<int64_t>(number);
        return true;
    }
    return false;
}

bool IsPlainGuid(const std::string& text) {
    if (text.empty() || text.size() > 64) {
        return false;
    }
    return std::all_of(text.begin(), text.end(), [](unsigned char c) {
        return std::isxdigit(c) || c == '-';
    });
}

bool AudienceMatches(const Json::Value& claims, const std::string& audience) {
    const Json::Value* value = nullptr;
    if (!claims.HasChild("aud", &value)) {
        return false;
    }
    if (value->Is<std::string>()) {
        return Auth::AuthHelper::ConstantTimeEqual(value->Get<std::string>(), audience);
    }
    if (const Json::JsonArray* array = value->TryGetArray()) {
        for (const Json::Value& item : *array) {
            if (item.Is<std::string>() &&
                Auth::AuthHelper::ConstantTimeEqual(item.Get<std::string>(), audience)) {
                return true;
            }
        }
    }
    return false;
}

}  // namespace

std::string Base64UrlEncode(std::string_view bytes) {
    std::string encoded(
        sodium_base64_ENCODED_LEN(bytes.size(), sodium_base64_VARIANT_URLSAFE_NO_PADDING), '\0');
    sodium_bin2base64(
        encoded.data(), encoded.size(),
        reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size(),
        sodium_base64_VARIANT_URLSAFE_NO_PADDING);
    encoded.resize(std::char_traits<char>::length(encoded.c_str()));
    return encoded;
}

bool Base64UrlDecode(std::string_view text, std::string& outBytes) {
    outBytes.clear();
    if (text.size() % 4 == 1) {
        return false;
    }
    std::string decoded(text.size() / 4 * 3 + 3, '\0');
    size_t decodedLength = 0;
    const char* end = nullptr;
    if (sodium_base642bin(
            reinterpret_cast<unsigned char*>(decoded.data()), decoded.size(),
            text.data(), text.size(), nullptr, &decodedLength, &end,
            sodium_base64_VARIANT_URLSAFE_NO_PADDING) != 0) {
        return false;
    }
    // The whole text must have been consumed: sodium stops at the first
    // character it can't read when told to ignore none, and reports success
    // for the part before it.
    if (end != text.data() + text.size()) {
        return false;
    }
    decoded.resize(decodedLength);
    outBytes = std::move(decoded);
    return true;
}

struct IdTokenVerifier::KeyCache {
    std::map<std::string, KeyPtr> keys;
    int64_t fetchedUs = 0;      // 0: never fetched
    int64_t attemptedUs = 0;    // the last fetch attempt, successful or not
};

IdTokenVerifier::IdTokenVerifier(
    Http::HttpClientPtr httpClient,
    std::string keysUrl,
    std::function<int64_t()> nowUs)
    : httpClient_(std::move(httpClient)),
      keysUrl_(std::move(keysUrl)),
      nowUs_(nowUs ? std::move(nowUs) : std::function<int64_t()>(Util::NowUs)),
      cache_(std::make_unique<KeyCache>()) {}

IdTokenVerifier::~IdTokenVerifier() = default;

void IdTokenVerifier::FetchKeysLocked(int64_t nowUs) {
    cache_->attemptedUs = nowUs;
    Http::HttpRequest request;
    request.url = keysUrl_;
    request.method = "GET";
    request.timeoutMilliseconds = kKeysTimeoutMilliseconds;
    request.connectTimeoutMilliseconds = kKeysConnectTimeoutMilliseconds;
    request.maxResponseBytes = kKeysMaxBytes;
    Http::HttpResponse response;
    try {
        response = httpClient_->Execute(request);
    } catch (const std::exception& error) {
        throw IdTokenError(std::string("the provider's keys could not be fetched: ") + error.what());
    }
    if (response.statusCode != 200) {
        throw IdTokenError(
            "the provider's keys answered " + std::to_string(response.statusCode));
    }
    Json::Value document = ParseJson(response.body);
    const Json::Value* keysValue = nullptr;
    if (!document.HasChild("keys", &keysValue) || keysValue->TryGetArray() == nullptr) {
        throw IdTokenError("the provider's keys are not a key set");
    }
    std::map<std::string, KeyPtr> keys;
    for (const Json::Value& entry : *keysValue->TryGetArray()) {
        if (StringClaim(entry, "kty") != "RSA") {
            continue;
        }
        const std::string keyId = StringClaim(entry, "kid");
        std::string modulus;
        std::string exponent;
        if (keyId.empty() ||
            !Base64UrlDecode(StringClaim(entry, "n"), modulus) ||
            !Base64UrlDecode(StringClaim(entry, "e"), exponent)) {
            continue;
        }
        KeyPtr key = MakeRsaPublicKey(modulus, exponent);
        if (!key || EVP_PKEY_get_bits(key.get()) < kMinimumKeyBits) {
            continue;
        }
        keys[keyId] = std::move(key);
    }
    cache_->keys = std::move(keys);
    cache_->fetchedUs = nowUs;
}

std::shared_ptr<void> IdTokenVerifier::FindKey(const std::string& keyId) {
    std::lock_guard<std::mutex> lock(mutex_);
    const int64_t nowUs = nowUs_();
    const int64_t lifetimeUs = kKeyLifetimeSeconds * 1000000LL;
    const bool stale =
        cache_->fetchedUs != 0 && nowUs - cache_->fetchedUs > lifetimeUs;
    if (stale) {
        cache_->keys.clear();
    }
    auto found = cache_->keys.find(keyId);
    if (found != cache_->keys.end()) {
        return found->second;
    }
    // Not cached. One fresh fetch, unless one was tried in the last minute.
    const bool mayFetch = cache_->attemptedUs == 0
        || nowUs - cache_->attemptedUs >= kRefetchSpacingSeconds * 1000000LL;
    if (!mayFetch) {
        return nullptr;
    }
    FetchKeysLocked(nowUs);
    found = cache_->keys.find(keyId);
    return found == cache_->keys.end() ? nullptr : found->second;
}

VerifiedIdToken IdTokenVerifier::Verify(
    std::string_view idToken, const IdTokenExpectations& expectations) {
    if (idToken.empty() || idToken.size() > kMaxTokenBytes) {
        throw IdTokenError("the token is empty or too long");
    }
    const size_t firstDot = idToken.find('.');
    const size_t secondDot =
        firstDot == std::string_view::npos ? firstDot : idToken.find('.', firstDot + 1);
    if (firstDot == std::string_view::npos || secondDot == std::string_view::npos ||
        idToken.find('.', secondDot + 1) != std::string_view::npos) {
        throw IdTokenError("the token does not have three parts");
    }
    const std::string_view headerPart = idToken.substr(0, firstDot);
    const std::string_view payloadPart =
        idToken.substr(firstDot + 1, secondDot - firstDot - 1);
    const std::string_view signaturePart = idToken.substr(secondDot + 1);

    std::string headerText;
    std::string payloadText;
    std::string signature;
    if (!Base64UrlDecode(headerPart, headerText) ||
        !Base64UrlDecode(payloadPart, payloadText) ||
        !Base64UrlDecode(signaturePart, signature)) {
        throw IdTokenError("the token is not base64url");
    }

    // The header first, and the algorithm before anything else is trusted.
    const Json::Value header = ParseJson(headerText);
    if (!header.HasChildren()) {
        throw IdTokenError("the token header is not an object");
    }
    if (StringClaim(header, "alg") != "RS256") {
        throw IdTokenError("the token's algorithm is not RS256");
    }
    const std::string keyId = StringClaim(header, "kid");
    if (keyId.empty()) {
        throw IdTokenError("the token names no key");
    }
    if (signature.empty()) {
        throw IdTokenError("the token has no signature");
    }

    std::shared_ptr<void> key = FindKey(keyId);
    if (!key) {
        throw IdTokenError("the token names a key the provider doesn't publish");
    }
    const std::string_view signedPart = idToken.substr(0, secondDot);
    if (!VerifyRs256(static_cast<EVP_PKEY*>(key.get()), signedPart, signature)) {
        throw IdTokenError("the token's signature is wrong");
    }

    // Signed by the provider's key. Now what it says.
    const Json::Value claims = ParseJson(payloadText);
    if (!claims.HasChildren()) {
        throw IdTokenError("the token's claims are not an object");
    }

    std::string expectedIssuer = expectations.issuer;
    const std::string tenantPlaceholder = "{tid}";
    const size_t placeholder = expectedIssuer.find(tenantPlaceholder);
    const std::string tenantId = StringClaim(claims, "tid");
    if (placeholder != std::string::npos) {
        if (!IsPlainGuid(tenantId)) {
            throw IdTokenError("the token's tenant is missing or not a GUID");
        }
        expectedIssuer.replace(placeholder, tenantPlaceholder.size(), tenantId);
    }
    const std::string issuer = StringClaim(claims, "iss");
    bool issuerMatches = !issuer.empty() &&
        AuthHelper::ConstantTimeEqual(issuer, expectedIssuer);
    for (const std::string& alternate : expectations.alternateIssuers) {
        if (!issuer.empty() && AuthHelper::ConstantTimeEqual(issuer, alternate)) {
            issuerMatches = true;
        }
    }
    if (!issuerMatches) {
        throw IdTokenError("the token's issuer is not the one expected");
    }
    if (expectations.audience.empty() ||
        !AudienceMatches(claims, expectations.audience)) {
        throw IdTokenError("the token's audience is not this application");
    }

    const int64_t nowSeconds = expectations.nowSeconds != 0
        ? expectations.nowSeconds
        : Util::NowUs() / 1000000LL;
    int64_t expires = 0;
    if (!NumberClaim(claims, "exp", expires)) {
        throw IdTokenError("the token has no expiry");
    }
    if (expires + kClockDriftSeconds < nowSeconds) {
        throw IdTokenError("the token has expired");
    }
    int64_t issuedAt = 0;
    if (!NumberClaim(claims, "iat", issuedAt)) {
        throw IdTokenError("the token has no issue time");
    }
    if (issuedAt - kClockDriftSeconds > nowSeconds) {
        throw IdTokenError("the token was issued in the future");
    }
    int64_t notBefore = 0;
    if (NumberClaim(claims, "nbf", notBefore) &&
        notBefore - kClockDriftSeconds > nowSeconds) {
        throw IdTokenError("the token is not valid yet");
    }

    const std::string nonce = StringClaim(claims, "nonce");
    if (expectations.nonce.empty() || nonce.empty() ||
        !AuthHelper::ConstantTimeEqual(nonce, expectations.nonce)) {
        throw IdTokenError("the token's nonce is not the one this sign-in started with");
    }

    VerifiedIdToken verified;
    verified.issuer = issuer;
    verified.subject = StringClaim(claims, "sub");
    if (verified.subject.empty()) {
        throw IdTokenError("the token has no subject");
    }
    verified.email = StringClaim(claims, "email");
    const Json::Value* emailVerified = nullptr;
    if (claims.HasChild("email_verified", &emailVerified)) {
        if (emailVerified->Is<bool>()) {
            verified.emailVerified = emailVerified->Get<bool>();
        } else if (emailVerified->Is<std::string>()) {
            verified.emailVerified = emailVerified->Get<std::string>() == "true";
        }
    }
    verified.preferredUsername = StringClaim(claims, "preferred_username");
    verified.name = StringClaim(claims, "name");
    verified.givenName = StringClaim(claims, "given_name");
    verified.familyName = StringClaim(claims, "family_name");
    verified.tenantId = tenantId;
    verified.objectId = StringClaim(claims, "oid");
    return verified;
}

}  // namespace Auth
