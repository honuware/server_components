#include "business_logic/auth/stand_in_identity_provider.h"

#include <cctype>
#include <cstdlib>
#include <stdexcept>

#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <sodium.h>

#include "business_logic/auth/form_encoding.h"
#include "business_logic/auth/id_token_verifier.h"
#include "util/clock.h"
#include "util/env.h"

namespace Auth {

namespace {

constexpr int64_t kTokenLifetimeSeconds = 3600;

std::string BigNumberBytes(EVP_PKEY* key, const char* name) {
    BIGNUM* number = nullptr;
    if (EVP_PKEY_get_bn_param(key, name, &number) != 1 || number == nullptr) {
        return "";
    }
    std::string bytes(static_cast<size_t>(BN_num_bytes(number)), '\0');
    BN_bn2bin(number, reinterpret_cast<unsigned char*>(bytes.data()));
    BN_free(number);
    return bytes;
}

std::string Sha256Base64Url(std::string_view text) {
    unsigned char digest[crypto_hash_sha256_BYTES];
    crypto_hash_sha256(
        digest, reinterpret_cast<const unsigned char*>(text.data()), text.size());
    return Base64UrlEncode(std::string_view(
        reinterpret_cast<const char*>(digest), sizeof(digest)));
}

std::string RandomCode() {
    unsigned char bytes[24];
    randombytes_buf(bytes, sizeof(bytes));
    return Base64UrlEncode(std::string_view(
        reinterpret_cast<const char*>(bytes), sizeof(bytes)));
}

Http::HttpResponse JsonResponse(int status, const std::string& body) {
    Http::HttpResponse response;
    response.statusCode = status;
    response.body = body;
    response.headers["Content-Type"] = "application/json";
    return response;
}

Http::HttpResponse InvalidGrant() {
    return JsonResponse(400, R"({"error":"invalid_grant"})");
}

std::string Param(
    const std::map<std::string, std::string>& params, const char* name) {
    auto found = params.find(name);
    return found == params.end() ? "" : found->second;
}

// The path of a URL: everything from the first / after the scheme and host,
// up to a query.
std::string PathOf(const std::string& url) {
    size_t start = 0;
    const size_t scheme = url.find("://");
    if (scheme != std::string::npos) {
        start = url.find('/', scheme + 3);
        if (start == std::string::npos) {
            return "/";
        }
    }
    const size_t end = url.find('?', start);
    return url.substr(start, end == std::string::npos ? std::string::npos : end - start);
}

}  // namespace

bool StandInSignInRequestedByEnvironment() {
    const char* value = std::getenv(kStandInSignInEnvVar);
    if (value == nullptr) {
        return false;
    }
    std::string text(value);
    for (char& c : text) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return text == "1" || text == "true";
}

// ---- JwtSigner ------------------------------------------------------------

struct JwtSigner::Impl {
    EVP_PKEY* key = nullptr;
    std::string keyId;
    ~Impl() { EVP_PKEY_free(key); }
};

JwtSigner::JwtSigner() : impl_(std::make_unique<Impl>()) {
    impl_->key = EVP_PKEY_Q_keygen(nullptr, nullptr, "RSA", static_cast<size_t>(2048));
    if (impl_->key == nullptr) {
        throw std::runtime_error("JwtSigner: could not make an RSA key");
    }
    unsigned char bytes[8];
    randombytes_buf(bytes, sizeof(bytes));
    impl_->keyId = "stand-in-" + Base64UrlEncode(std::string_view(
        reinterpret_cast<const char*>(bytes), sizeof(bytes)));
}

JwtSigner::~JwtSigner() = default;

const std::string& JwtSigner::KeyId() const { return impl_->keyId; }

std::string JwtSigner::KeySetJson() const {
    Json::JsonObject entry;
    entry["kty"] = Json::Value("RSA");
    entry["use"] = Json::Value("sig");
    entry["alg"] = Json::Value("RS256");
    entry["kid"] = Json::Value(impl_->keyId);
    entry["n"] = Json::Value(Base64UrlEncode(BigNumberBytes(impl_->key, OSSL_PKEY_PARAM_RSA_N)));
    entry["e"] = Json::Value(Base64UrlEncode(BigNumberBytes(impl_->key, OSSL_PKEY_PARAM_RSA_E)));
    Json::JsonArray keys;
    keys.emplace_back(entry);
    Json::JsonObject document;
    document["keys"] = Json::Value(keys);
    return Json::Value(document).ToString();
}

std::string JwtSigner::Sign(
    std::string_view headerJson, std::string_view payloadJson) const {
    const std::string signedPart =
        Base64UrlEncode(headerJson) + "." + Base64UrlEncode(payloadJson);
    EVP_MD_CTX* context = EVP_MD_CTX_new();
    size_t signatureLength = 0;
    std::string signature;
    const bool ok = context != nullptr
        && EVP_DigestSignInit(context, nullptr, EVP_sha256(), nullptr, impl_->key) == 1
        && EVP_DigestSign(
               context, nullptr, &signatureLength,
               reinterpret_cast<const unsigned char*>(signedPart.data()),
               signedPart.size()) == 1
        && (signature.resize(signatureLength), true)
        && EVP_DigestSign(
               context,
               reinterpret_cast<unsigned char*>(signature.data()), &signatureLength,
               reinterpret_cast<const unsigned char*>(signedPart.data()),
               signedPart.size()) == 1;
    EVP_MD_CTX_free(context);
    if (!ok) {
        throw std::runtime_error("JwtSigner: signing failed");
    }
    signature.resize(signatureLength);
    return signedPart + "." + Base64UrlEncode(signature);
}

std::string JwtSigner::SignRs256(std::string_view payloadJson) const {
    Json::JsonObject header;
    header["alg"] = Json::Value("RS256");
    header["typ"] = Json::Value("JWT");
    header["kid"] = Json::Value(impl_->keyId);
    return Sign(Json::Value(header).ToString(), payloadJson);
}

// ---- StandInIdentityProvider ----------------------------------------------

struct StandInIdentityProvider::PendingCode {
    std::string provider;
    std::string clientId;
    std::string redirectUri;
    std::string nonce;
    std::string codeChallenge;
    StandInIdentity identity;
};

StandInIdentityProvider::StandInIdentityProvider() = default;
StandInIdentityProvider::~StandInIdentityProvider() = default;

JwtSigner& StandInIdentityProvider::Signer() { return signer_; }

std::string StandInIdentityProvider::AuthorizePath(std::string_view provider) {
    return "/api/stand_in_idp/" + std::string(provider) + "/authorize";
}
std::string StandInIdentityProvider::CompletePath(std::string_view provider) {
    return "/api/stand_in_idp/" + std::string(provider) + "/complete";
}
std::string StandInIdentityProvider::TokenPath(std::string_view provider) {
    return "/api/stand_in_idp/" + std::string(provider) + "/token";
}
std::string StandInIdentityProvider::KeysPath() { return "/api/stand_in_idp/keys"; }

void StandInIdentityProvider::OverrideClaims(Json::JsonObject claims) {
    std::lock_guard<std::mutex> lock(mutex_);
    claimOverrides_ = std::move(claims);
}

void StandInIdentityProvider::SignWithUnpublishedKey(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    useUnpublishedSigner_ = enabled;
}

std::string StandInIdentityProvider::Complete(
    std::string_view provider,
    const std::map<std::string, std::string>& authorizeParams,
    const StandInIdentity& identity) {
    PendingCode pending;
    pending.provider = std::string(provider);
    pending.clientId = Param(authorizeParams, "client_id");
    pending.redirectUri = Param(authorizeParams, "redirect_uri");
    pending.nonce = Param(authorizeParams, "nonce");
    pending.codeChallenge = Param(authorizeParams, "code_challenge");
    pending.identity = identity;
    const std::string state = Param(authorizeParams, "state");
    if ((provider != "google" && provider != "microsoft") ||
        pending.clientId.empty() || pending.redirectUri.empty() ||
        pending.codeChallenge.empty() ||
        Param(authorizeParams, "code_challenge_method") != "S256" ||
        identity.email.empty()) {
        return "";
    }
    const std::string code = RandomCode();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        codes_[code] = pending;
    }
    const std::string separator =
        pending.redirectUri.find('?') == std::string::npos ? "?" : "&";
    return pending.redirectUri + separator
        + BuildFormEncoded({ {"code", code}, {"state", state} });
}

std::string StandInIdentityProvider::IssueToken(
    std::string_view provider, const PendingCode& pending) {
    const int64_t now = Util::NowUs() / 1000000LL;
    const StandInIdentity& who = pending.identity;
    Json::JsonObject claims;
    claims["aud"] = Json::Value(pending.clientId);
    claims["iat"] = Json::Value(now);
    claims["exp"] = Json::Value(now + kTokenLifetimeSeconds);
    claims["nonce"] = Json::Value(pending.nonce);
    claims["email"] = Json::Value(who.email);
    claims["name"] = Json::Value(who.firstName + " " + who.lastName);
    claims["given_name"] = Json::Value(who.firstName);
    claims["family_name"] = Json::Value(who.lastName);
    if (provider == "google") {
        claims["iss"] = Json::Value("https://accounts.google.com");
        claims["sub"] = Json::Value(who.subject);
        claims["email_verified"] = Json::Value(who.emailVerified);
    } else {
        // Microsoft: the issuer holds the tenant, `sub` is only unique per
        // application (so a client must key on tid + oid), and there is no
        // email_verified claim at all.
        claims["iss"] = Json::Value(
            "https://login.microsoftonline.com/" + who.tenantId + "/v2.0");
        claims["tid"] = Json::Value(who.tenantId);
        claims["oid"] = Json::Value(who.subject);
        claims["sub"] = Json::Value("pairwise-" + who.subject);
    }
    for (const auto& [name, value] : claimOverrides_) {
        if (value.IsNull()) {
            claims.erase(name);
        } else {
            claims[name] = value;
        }
    }
    const JwtSigner& signer = useUnpublishedSigner_ ? unpublishedSigner_ : signer_;
    return signer.SignRs256(Json::Value(claims).ToString());
}

Http::HttpResponse StandInIdentityProvider::Token(
    std::string_view provider, std::string_view formBody) {
    const std::map<std::string, std::string> form = ParseFormEncoded(formBody);
    const std::string code = Param(form, "code");
    PendingCode pending;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto found = codes_.find(code);
        // A code is gone the first time it is presented, right or wrong.
        if (code.empty() || found == codes_.end()) {
            return InvalidGrant();
        }
        pending = found->second;
        codes_.erase(found);
    }
    if (pending.provider != provider
        || Param(form, "grant_type") != "authorization_code"
        || Param(form, "client_id") != pending.clientId
        || Param(form, "client_secret").empty()
        || Param(form, "redirect_uri") != pending.redirectUri
        || Param(form, "code_verifier").empty()
        || Sha256Base64Url(Param(form, "code_verifier")) != pending.codeChallenge) {
        return InvalidGrant();
    }
    std::string idToken;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        idToken = IssueToken(provider, pending);
    }
    Json::JsonObject body;
    body["id_token"] = Json::Value(idToken);
    body["access_token"] = Json::Value("stand-in-access-token");
    body["token_type"] = Json::Value("Bearer");
    return JsonResponse(200, Json::Value(body).ToString());
}

Http::HttpResponse StandInIdentityProvider::Keys() const {
    return JsonResponse(200, signer_.KeySetJson());
}

Http::HttpResponse StandInIdentityProvider::Handle(const Http::HttpRequest& request) {
    const std::string path = PathOf(request.url);
    if (path == KeysPath()) {
        return Keys();
    }
    for (const char* provider : { "google", "microsoft" }) {
        if (path == TokenPath(provider) && request.method == "POST") {
            return Token(provider, request.body);
        }
    }
    return JsonResponse(404, R"({"error":"not_found"})");
}

std::shared_ptr<StandInIdentityProvider> MakeStandInIdentityProviderFromEnvironment() {
    if (!StandInSignInRequestedByEnvironment()) {
        return nullptr;
    }
    return std::make_shared<StandInIdentityProvider>();
}

}  // namespace Auth
