#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>
#include <string_view>

#include "util/http/http_client.h"

namespace Auth {

// Base64url, as a JWT writes it: URL-safe alphabet, no padding. Decode returns
// false for anything that isn't exactly that (padding, a stray character, a
// length that no input could make).
std::string Base64UrlEncode(std::string_view bytes);
bool Base64UrlDecode(std::string_view text, std::string& outBytes);

// Why an ID token was refused. The text is for the log; callers show a person
// nothing more than "that sign-in didn't work".
class IdTokenError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// What the sign-in expects the token to say.
struct IdTokenExpectations {
    // Our client ID at the provider.
    std::string audience;
    // The issuer, exactly. Microsoft's common endpoint issues tokens whose
    // issuer holds the signing tenant's id, so there the expected issuer
    // contains "{tid}", which is replaced by the token's own `tid` claim
    // (itself checked to be a plain GUID) before the two are compared.
    std::string issuer;
    // Other issuers the provider also uses for the same tokens (Google's
    // `iss` is either `https://accounts.google.com` or `accounts.google.com`).
    // Compared exactly, like `issuer`.
    std::vector<std::string> alternateIssuers;
    // The nonce the sign-in started with.
    std::string nonce;
    // Seconds since epoch. 0 means now, by Util::NowUs (so the test clock
    // moves it).
    int64_t nowSeconds = 0;
};

// The claims a verified token carries, for the ones we use.
struct VerifiedIdToken {
    std::string issuer;
    // `sub`: the provider's stable id for the account, per application.
    std::string subject;
    std::string email;
    // The token's email_verified claim. Google sets it; Microsoft doesn't, and
    // its email claim is never to be trusted whatever it says.
    bool emailVerified = false;
    // Microsoft's sign-in name, usually the address. Only a hint: like the
    // email claim it is never proof of who owns an address.
    std::string preferredUsername;
    std::string name;
    std::string givenName;
    std::string familyName;
    // Microsoft's tenant and object ids ("" for Google).
    std::string tenantId;
    std::string objectId;
};

// VAMP Phase 22.2: checks an OpenID Connect ID token. RS256 only: any other
// algorithm, `none` included, is refused before the signature is looked at.
//
// The provider's published keys are fetched from `keysUrl` through the
// HttpClient (with a timeout and a size limit) and cached. A token naming a
// key we don't have triggers one fresh fetch, but never more than one a
// minute, so a flood of forged key ids can't turn into a flood of requests to
// the provider. A cached key is trusted for a day at most.
class IdTokenVerifier {
public:
    static constexpr int64_t kClockDriftSeconds = 120;
    static constexpr int64_t kRefetchSpacingSeconds = 60;
    static constexpr int64_t kKeyLifetimeSeconds = 24 * 60 * 60;
    static constexpr int kMinimumKeyBits = 2048;

    // `nowUs` gives the time the cache and its refetch limit run on; the
    // default is Util::NowUs.
    IdTokenVerifier(
        Http::HttpClientPtr httpClient,
        std::string keysUrl,
        std::function<int64_t()> nowUs = nullptr);
    ~IdTokenVerifier();
    IdTokenVerifier(const IdTokenVerifier&) = delete;
    IdTokenVerifier& operator=(const IdTokenVerifier&) = delete;

    // Throws IdTokenError when the token isn't good.
    VerifiedIdToken Verify(
        std::string_view idToken, const IdTokenExpectations& expectations);

private:
    struct KeyCache;

    // Returns the key for `keyId`, fetching the provider's keys once if it
    // isn't cached and the last fetch was long enough ago. Null if not found.
    std::shared_ptr<void> FindKey(const std::string& keyId);
    void FetchKeysLocked(int64_t nowUs);

    Http::HttpClientPtr httpClient_;
    std::string keysUrl_;
    std::function<int64_t()> nowUs_;
    std::mutex mutex_;
    std::unique_ptr<KeyCache> cache_;
};

}  // namespace Auth
