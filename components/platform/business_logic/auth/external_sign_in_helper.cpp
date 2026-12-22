#include "business_logic/auth/external_sign_in_helper.h"

#include <algorithm>
#include <stdexcept>

#include <sodium.h>

#include "business_logic/auth/auth_helper.h"
#include "business_logic/auth/external_login_linker.h"
#include "business_logic/auth/form_encoding.h"
#include "db_schema/person_external_logins.h"
#include "sql_util/table_helpers/external_login_codes.h"
#include "util/clock.h"
#include "util/json_value.h"
#include "util/logging.h"
#include "util/secrets/secret_keys.h"

namespace Auth {

namespace {

constexpr long kTokenTimeoutMilliseconds = 10000;
constexpr long kTokenConnectTimeoutMilliseconds = 5000;
constexpr size_t kTokenMaxBytes = 64 * 1024;

constexpr std::string_view kGoogleAuthorizeUrl = "https://accounts.google.com/o/oauth2/v2/auth";
constexpr std::string_view kGoogleTokenUrl = "https://oauth2.googleapis.com/token";
constexpr std::string_view kGoogleKeysUrl = "https://www.googleapis.com/oauth2/v3/certs";
constexpr std::string_view kGoogleIssuer = "https://accounts.google.com";
// Google's documentation says `iss` is either form.
constexpr std::string_view kGoogleIssuerWithoutScheme = "accounts.google.com";
constexpr std::string_view kMicrosoftAuthorizeUrl =
    "https://login.microsoftonline.com/common/oauth2/v2.0/authorize";
constexpr std::string_view kMicrosoftTokenUrl =
    "https://login.microsoftonline.com/common/oauth2/v2.0/token";
constexpr std::string_view kMicrosoftKeysUrl =
    "https://login.microsoftonline.com/common/discovery/v2.0/keys";
// {tid} is the signing tenant, put in by IdTokenVerifier.
constexpr std::string_view kMicrosoftIssuer = "https://login.microsoftonline.com/{tid}/v2.0";

std::string RandomToken(size_t byteCount) {
    AuthHelper auth;
    Blob bytes = auth.RandomBytes(byteCount);
    std::string raw(bytes.size(), '\0');
    for (size_t i = 0; i < bytes.size(); ++i) {
        raw[i] = static_cast<char>(bytes[i]);
    }
    return Base64UrlEncode(raw);
}

std::string Sha256Base64Url(std::string_view text) {
    unsigned char digest[crypto_hash_sha256_BYTES];
    crypto_hash_sha256(
        digest, reinterpret_cast<const unsigned char*>(text.data()), text.size());
    return Base64UrlEncode(std::string_view(
        reinterpret_cast<const char*>(digest), sizeof(digest)));
}

// A 32-byte HMAC key from the secret's text.
void DeriveKey(const std::string& secret, unsigned char (&key)[crypto_auth_hmacsha256_KEYBYTES]) {
    crypto_generichash(
        key, sizeof(key),
        reinterpret_cast<const unsigned char*>(secret.data()), secret.size(),
        nullptr, 0);
}

std::string SignState(const std::string& secret, const std::string& payloadPart) {
    unsigned char key[crypto_auth_hmacsha256_KEYBYTES];
    DeriveKey(secret, key);
    unsigned char mac[crypto_auth_hmacsha256_BYTES];
    crypto_auth_hmacsha256(
        mac, reinterpret_cast<const unsigned char*>(payloadPart.data()),
        payloadPart.size(), key);
    return Base64UrlEncode(std::string_view(reinterpret_cast<const char*>(mac), sizeof(mac)));
}

bool VerifyStateSignature(
    const std::string& secret, const std::string& payloadPart, const std::string& signaturePart) {
    std::string mac;
    if (!Base64UrlDecode(signaturePart, mac) || mac.size() != crypto_auth_hmacsha256_BYTES) {
        return false;
    }
    unsigned char key[crypto_auth_hmacsha256_KEYBYTES];
    DeriveKey(secret, key);
    return crypto_auth_hmacsha256_verify(
               reinterpret_cast<const unsigned char*>(mac.data()),
               reinterpret_cast<const unsigned char*>(payloadPart.data()),
               payloadPart.size(), key) == 0;
}

std::string StringOf(const Json::Value& object, std::string_view name) {
    const Json::Value* value = nullptr;
    if (object.HasChild(name, &value) && value->Is<std::string>()) {
        return value->Get<std::string>();
    }
    return "";
}

std::string WithoutTrailingSlash(std::string text) {
    while (!text.empty() && text.back() == '/') {
        text.pop_back();
    }
    return text;
}

// "Pat Lee" -> "Pat", "Lee": only for a provider that gave a single name.
void SplitName(const std::string& name, std::string& first, std::string& last) {
    const size_t space = name.find_last_of(' ');
    if (space == std::string::npos) {
        first = name;
        return;
    }
    first = name.substr(0, space);
    last = name.substr(space + 1);
}

int64_t SqlNowUs(Transaction& transaction) {
    return std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT now_us()"));
}

}  // namespace

ExternalSignInHelper::ExternalSignInHelper(
    Http::HttpClientPtr httpClient,
    std::shared_ptr<StandInIdentityProvider> standIn)
    : httpClient_(std::move(httpClient)), standIn_(std::move(standIn)) {}

bool ExternalSignInHelper::IsKnownProvider(std::string_view provider) {
    return provider == DbSchema::kExternalProviderGoogle
        || provider == DbSchema::kExternalProviderMicrosoft;
}

std::vector<std::string> ExternalSignInHelper::ProvidersFromSetting(
    std::string_view setting) {
    if (setting == "both") {
        return { std::string(DbSchema::kExternalProviderGoogle),
                 std::string(DbSchema::kExternalProviderMicrosoft) };
    }
    if (IsKnownProvider(setting)) {
        return { std::string(setting) };
    }
    return {};
}

std::vector<std::string> ExternalSignInHelper::EnabledProviders(
    const SignInSite& studio) const {
    std::vector<std::string> providers;
    studio.transactionProvider->RunInTransaction([&](Transaction& transaction) {
        providers = ProvidersFromSetting(
            studio.secrets->LookupSecret(transaction, Secrets::kExternalSignIn));
    });
    return providers;
}

ExternalSignInHelper::ProviderEndpoints ExternalSignInHelper::EndpointsFor(
    const SignInSite& platform, std::string_view provider) const {
    ProviderEndpoints endpoints;
    std::string address;
    platform.transactionProvider->RunInTransaction([&](Transaction& transaction) {
        const bool google = provider == DbSchema::kExternalProviderGoogle;
        address = WithoutTrailingSlash(
            platform.secrets->LookupSecret(transaction, Secrets::kExternalSignInAddress));
        endpoints.clientId = platform.secrets->LookupSecret(
            transaction, google ? Secrets::kExternalSignInGoogleClientId
                                : Secrets::kExternalSignInMicrosoftClientId);
        endpoints.clientSecret = platform.secrets->LookupSecret(
            transaction, google ? Secrets::kExternalSignInGoogleClientSecret
                                : Secrets::kExternalSignInMicrosoftClientSecret);
    });
    if (address.empty()) {
        throw std::runtime_error(
            std::string(Secrets::kExternalSignInAddress) + " is not set on the platform site");
    }
    if (endpoints.clientId.empty() || endpoints.clientSecret.empty()) {
        throw std::runtime_error(
            "the platform site has no client ID and secret for " + std::string(provider));
    }
    endpoints.redirectUri = address + kReturnPath;
    endpoints.scope = "openid email profile";
    if (provider == DbSchema::kExternalProviderGoogle) {
        endpoints.issuer = std::string(kGoogleIssuer);
        endpoints.alternateIssuers = { std::string(kGoogleIssuerWithoutScheme) };
    } else {
        endpoints.issuer = std::string(kMicrosoftIssuer);
    }
    if (standIn_) {
        endpoints.authorizeUrl = address + StandInIdentityProvider::AuthorizePath(provider);
        endpoints.tokenUrl = address + StandInIdentityProvider::TokenPath(provider);
        endpoints.keysUrl = address + StandInIdentityProvider::KeysPath();
    } else if (provider == DbSchema::kExternalProviderGoogle) {
        endpoints.authorizeUrl = std::string(kGoogleAuthorizeUrl);
        endpoints.tokenUrl = std::string(kGoogleTokenUrl);
        endpoints.keysUrl = std::string(kGoogleKeysUrl);
    } else {
        endpoints.authorizeUrl = std::string(kMicrosoftAuthorizeUrl);
        endpoints.tokenUrl = std::string(kMicrosoftTokenUrl);
        endpoints.keysUrl = std::string(kMicrosoftKeysUrl);
    }
    return endpoints;
}

std::string ExternalSignInHelper::StateCookieKey(
    Transaction& transaction, const SignInSite& platform) const {
    std::string key = platform.secrets->LookupSecret(
        transaction, Secrets::kExternalSignInCookieKey);
    if (key.empty()) {
        key = RandomToken(32);
        platform.secrets->AddSecret(transaction, Secrets::kExternalSignInCookieKey, key);
    }
    return key;
}

IdTokenVerifier& ExternalSignInHelper::VerifierFor(const std::string& keysUrl) {
    std::lock_guard<std::mutex> lock(verifiersMutex_);
    auto& slot = verifiers_[keysUrl];
    if (!slot) {
        slot = std::make_unique<IdTokenVerifier>(httpClient_, keysUrl);
    }
    return *slot;
}

ExternalSignInStart ExternalSignInHelper::Start(
    const SignInSite& platform,
    const StudioLookup& findStudio,
    std::string_view provider,
    std::string_view siteKey,
    std::string_view browserBindingHash) {
    ExternalSignInStart start;
    if (!IsKnownProvider(provider)) {
        start.error = "unknown provider";
        return start;
    }
    if (!IsWellFormedBrowserBinding(browserBindingHash)) {
        // A code made without one could be finished from any browser.
        start.error = "no browser binding";
        return start;
    }
    std::optional<SignInSite> studio = findStudio(siteKey);
    if (!studio) {
        start.error = "no such site";
        return start;
    }
    const std::vector<std::string> enabled = EnabledProviders(*studio);
    if (std::find(enabled.begin(), enabled.end(), std::string(provider)) == enabled.end()) {
        start.error = "the site has not turned on " + std::string(provider);
        return start;
    }

    try {
        ProviderEndpoints endpoints = EndpointsFor(platform, provider);
        const std::string state = RandomToken(24);
        const std::string nonce = RandomToken(24);
        const std::string verifier = RandomToken(32);

        Json::JsonObject payload;
        payload["s"] = Json::Value(state);
        payload["n"] = Json::Value(nonce);
        payload["v"] = Json::Value(verifier);
        payload["p"] = Json::Value(std::string(provider));
        // The studio's own key for itself, which is what its finish endpoint
        // sees (empty on a server with no tenancy, whatever `site=` said).
        payload["k"] = Json::Value(studio->siteKey);
        // The browser binding's hash, which the code will be stored under.
        payload["b"] = Json::Value(std::string(browserBindingHash));
        payload["e"] = Json::Value(Util::NowUs() / 1000000LL + kStateLifetimeSeconds);
        const std::string payloadPart = Base64UrlEncode(Json::Value(payload).ToString());
        platform.transactionProvider->RunInTransaction([&](Transaction& transaction) {
            start.stateCookie =
                payloadPart + "." + SignState(StateCookieKey(transaction, platform), payloadPart);
        });

        std::vector<std::pair<std::string, std::string>> query = {
            {"response_type", "code"},
            {"client_id", endpoints.clientId},
            {"redirect_uri", endpoints.redirectUri},
            {"scope", endpoints.scope},
            {"state", state},
            {"nonce", nonce},
            {"code_challenge", Sha256Base64Url(verifier)},
            {"code_challenge_method", "S256"},
            // Let the person pick the account instead of signing the last one in.
            {"prompt", "select_account"},
        };
        if (provider == DbSchema::kExternalProviderMicrosoft) {
            query.emplace_back("response_mode", "query");
        }
        start.redirectUrl = endpoints.authorizeUrl + "?" + BuildFormEncoded(query);
        start.ok = true;
    } catch (const std::exception& error) {
        start.error = error.what();
    }
    return start;
}

ExternalSignInReturn ExternalSignInHelper::Return(
    const SignInSite& platform,
    const StudioLookup& findStudio,
    std::string_view stateCookie,
    const std::map<std::string, std::string>& query) {
    ExternalSignInReturn result;

    // 1. The cookie: ours, whole, and not too old.
    const size_t dot = stateCookie.find('.');
    if (dot == std::string_view::npos) {
        result.error = "no state cookie";
        return result;
    }
    const std::string payloadPart(stateCookie.substr(0, dot));
    const std::string signaturePart(stateCookie.substr(dot + 1));
    std::string cookieSecret;
    platform.transactionProvider->RunInTransaction([&](Transaction& transaction) {
        cookieSecret = platform.secrets->LookupSecret(
            transaction, Secrets::kExternalSignInCookieKey);
    });
    std::string payloadText;
    if (cookieSecret.empty() ||
        !VerifyStateSignature(cookieSecret, payloadPart, signaturePart) ||
        !Base64UrlDecode(payloadPart, payloadText)) {
        result.error = "the state cookie is not ours";
        return result;
    }
    Json::Value payload;
    try {
        payload = Json::Value::FromText(payloadText);
    } catch (const std::exception&) {
        result.error = "the state cookie is not readable";
        return result;
    }
    const std::string cookieState = StringOf(payload, "s");
    const std::string nonce = StringOf(payload, "n");
    const std::string verifier = StringOf(payload, "v");
    const std::string provider = StringOf(payload, "p");
    const std::string siteKey = StringOf(payload, "k");
    const std::string browserBindingHash = StringOf(payload, "b");
    int64_t expires = 0;
    const Json::Value* expiresValue = nullptr;
    if (payload.HasChild("e", &expiresValue) && expiresValue->Is<int64_t>()) {
        expires = expiresValue->Get<int64_t>();
    }
    if (cookieState.empty() || nonce.empty() || verifier.empty() ||
        !IsKnownProvider(provider) || !IsWellFormedBrowserBinding(browserBindingHash)) {
        result.error = "the state cookie is incomplete";
        return result;
    }

    // 2. The studio it names: the only place the person can be sent back to.
    std::optional<SignInSite> studio = findStudio(siteKey);
    std::string studioBase;
    if (studio) {
        studio->transactionProvider->RunInTransaction([&](Transaction& transaction) {
            studioBase = WithoutTrailingSlash(studio->secrets->LookupSecret(
                transaction, Secrets::kWebsiteAddressLogin));
        });
    }
    if (!studio || studioBase.empty()) {
        result.error = "the site in the state cookie is gone";
        return result;
    }
    result.studioKnown = true;
    auto fail = [&](const std::string& word, const std::string& why) {
        result.ok = false;
        result.error = why;
        result.redirectUrl = studioBase + kStudioFinishPath + "?error=" + word;
        return result;
    };

    if (Util::NowUs() / 1000000LL > expires) {
        return fail("failed", "the sign-in took too long");
    }
    auto stateIt = query.find("state");
    if (stateIt == query.end() ||
        !AuthHelper::ConstantTimeEqual(stateIt->second, cookieState)) {
        return fail("failed", "the state does not match the cookie's");
    }
    if (query.count("error") != 0) {
        // The person said no at the provider's page, or it refused.
        return fail("cancelled", "the provider answered " + query.at("error"));
    }
    auto codeIt = query.find("code");
    if (codeIt == query.end() || codeIt->second.empty()) {
        return fail("failed", "the provider sent no code");
    }

    // 3. The studio may have turned the provider off since the person started.
    const std::vector<std::string> enabled = EnabledProviders(*studio);
    if (std::find(enabled.begin(), enabled.end(), provider) == enabled.end()) {
        return fail("failed", "the site has turned off " + provider);
    }

    try {
        ProviderEndpoints endpoints = EndpointsFor(platform, provider);

        // 4. The code for the ID token, server to server, with PKCE.
        Http::HttpRequest tokenRequest;
        tokenRequest.url = endpoints.tokenUrl;
        tokenRequest.method = "POST";
        tokenRequest.headers["Content-Type"] = "application/x-www-form-urlencoded";
        tokenRequest.headers["Accept"] = "application/json";
        tokenRequest.body = BuildFormEncoded({
            {"grant_type", "authorization_code"},
            {"code", codeIt->second},
            {"redirect_uri", endpoints.redirectUri},
            {"client_id", endpoints.clientId},
            {"client_secret", endpoints.clientSecret},
            {"code_verifier", verifier},
        });
        tokenRequest.timeoutMilliseconds = kTokenTimeoutMilliseconds;
        tokenRequest.connectTimeoutMilliseconds = kTokenConnectTimeoutMilliseconds;
        tokenRequest.maxResponseBytes = kTokenMaxBytes;
        // The providers are on the public internet; the stand-in is on ours.
        tokenRequest.webOnly = (standIn_ == nullptr);
        Http::HttpResponse tokenResponse = httpClient_->Execute(tokenRequest);
        if (tokenResponse.statusCode != 200) {
            return fail("failed", "the token swap answered "
                                      + std::to_string(tokenResponse.statusCode));
        }
        const Json::Value tokenBody = Json::Value::FromText(tokenResponse.body);
        const std::string idToken = StringOf(tokenBody, "id_token");

        // 5. The token.
        IdTokenExpectations expectations;
        expectations.audience = endpoints.clientId;
        expectations.issuer = endpoints.issuer;
        expectations.alternateIssuers = endpoints.alternateIssuers;
        expectations.nonce = nonce;
        VerifiedIdToken verified = VerifierFor(endpoints.keysUrl).Verify(idToken, expectations);

        // 6. Who it is. Google's subject is the account's id; Microsoft's is
        // per application, so the tenant and the object id together are.
        TableHelpers::ExternalLoginCodeIdentity codeIdentity;
        codeIdentity.provider = provider;
        if (provider == DbSchema::kExternalProviderMicrosoft) {
            if (verified.tenantId.empty() || verified.objectId.empty()) {
                return fail("failed", "the Microsoft token has no tenant or object id");
            }
            codeIdentity.subject = verified.tenantId + "." + verified.objectId;
            codeIdentity.email = verified.email;
            if (codeIdentity.email.empty() &&
                verified.preferredUsername.find('@') != std::string::npos) {
                codeIdentity.email = verified.preferredUsername;
            }
            // Never: Microsoft says its email claim can't be trusted.
            codeIdentity.emailVerified = false;
        } else {
            codeIdentity.subject = verified.subject;
            codeIdentity.email = verified.email;
            codeIdentity.emailVerified = verified.emailVerified;
        }
        codeIdentity.firstName = verified.givenName;
        codeIdentity.lastName = verified.familyName;
        if (codeIdentity.firstName.empty() && codeIdentity.lastName.empty()) {
            SplitName(verified.name, codeIdentity.firstName, codeIdentity.lastName);
        }

        // 7. A one-time code, in the studio's own database, good only
        // alongside the browser binding the sign-in was started with.
        const std::string code = RandomToken(24);
        studio->transactionProvider->RunInTransaction([&](Transaction& transaction) {
            TableHelpers::ExternalLoginCodes codes(studio->databaseHelper);
            codes.AddCode(
                transaction, HashExternalLoginCode(code, browserBindingHash), codeIdentity,
                studio->siteKey,
                SqlNowUs(transaction) + kCodeLifetimeUs);
        });

        result.ok = true;
        result.redirectUrl = studioBase + kStudioFinishPath + "?code=" + code;
        return result;
    } catch (const std::exception& error) {
        return fail("failed", error.what());
    }
}

}  // namespace Auth
