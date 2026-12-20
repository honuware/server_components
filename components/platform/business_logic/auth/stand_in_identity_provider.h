#pragma once

#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

#include "util/http/http_client.h"
#include "util/json_value.h"

namespace Auth {

// Environment variable that turns the stand-in on for a running server (the
// walkthrough sets it). ServerConfig::ValidateProdEnvironment refuses a
// production server with it set.
constexpr const char* kStandInSignInEnvVar = "HONUWARE_STAND_IN_SIGN_IN";

// True when the environment variable is set to 1 or true.
bool StandInSignInRequestedByEnvironment();

// Signs RS256 JWTs with a 2048-bit key made in the constructor, and publishes
// the public half as a key set. Tests make a second one to be "the wrong key".
class JwtSigner {
public:
    JwtSigner();
    ~JwtSigner();
    JwtSigner(const JwtSigner&) = delete;
    JwtSigner& operator=(const JwtSigner&) = delete;

    const std::string& KeyId() const;
    // {"keys":[{"kty":"RSA","kid":...,"n":...,"e":...}]}
    std::string KeySetJson() const;
    // `header.payload.signature` from the two JSON texts exactly as given, so
    // a test can build a header that says anything.
    std::string Sign(std::string_view headerJson, std::string_view payloadJson) const;
    // Signs with a header naming RS256 and this key.
    std::string SignRs256(std::string_view payloadJson) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Who the stand-in's sign-in page signs in as.
struct StandInIdentity {
    std::string email;
    // Google's `sub`; for Microsoft, the object id (its tenant id is below).
    std::string subject;
    bool emailVerified = true;
    std::string firstName;
    std::string lastName;
    // Microsoft only: the tenant id, a GUID.
    std::string tenantId = "9188040d-6c67-4c5b-b112-36a304b66dad";
};

// VAMP Phase 22.7: a pretend Google and Microsoft. Neither has a sandbox like
// Square's, and their real sign-in pages block automated browsers, so the
// tests and the walkthrough sign in against this instead: the keys, a sign-in
// page, and the code-for-token swap, with tokens shaped like the real ones
// (the same issuers, claims and signing). It proves OUR side of the exchange;
// signing in with real accounts (22.9) proves theirs.
//
// Nothing here is reachable in production: the routes answer 404 unless a
// server registers one of these, and a production server refuses to start
// with HONUWARE_STAND_IN_SIGN_IN set.
class StandInIdentityProvider {
public:
    StandInIdentityProvider();
    ~StandInIdentityProvider();
    StandInIdentityProvider(const StandInIdentityProvider&) = delete;
    StandInIdentityProvider& operator=(const StandInIdentityProvider&) = delete;

    static std::string AuthorizePath(std::string_view provider);
    static std::string CompletePath(std::string_view provider);
    static std::string TokenPath(std::string_view provider);
    static std::string KeysPath();

    // The sign-in page. `authorizeParams` is the query the browser arrived
    // with (client_id, redirect_uri, state, nonce, code_challenge,
    // code_challenge_method). Returns the address to send the browser back to
    // with a fresh code, or "" when the request is malformed.
    std::string Complete(
        std::string_view provider,
        const std::map<std::string, std::string>& authorizeParams,
        const StandInIdentity& identity);

    // The token endpoint: a form POST with grant_type, code, redirect_uri,
    // client_id, client_secret and code_verifier. 200 with an id_token, or 400
    // `invalid_grant`. A code works once, and only with the verifier whose
    // hash was sent at the start.
    Http::HttpResponse Token(std::string_view provider, std::string_view formBody);

    Http::HttpResponse Keys() const;

    // Routes a request by its path: for an HttpClient double that stands in
    // for the provider's servers. 404 for anything else.
    Http::HttpResponse Handle(const Http::HttpRequest& request);

    // For tests: claims set on every token issued from now on (a null value
    // removes the claim), and signing with a key the key set doesn't publish.
    void OverrideClaims(Json::JsonObject claims);
    void SignWithUnpublishedKey(bool enabled);

    JwtSigner& Signer();

private:
    struct PendingCode;

    std::string IssueToken(
        std::string_view provider, const PendingCode& pending);

    mutable std::mutex mutex_;
    JwtSigner signer_;
    JwtSigner unpublishedSigner_;
    bool useUnpublishedSigner_ = false;
    Json::JsonObject claimOverrides_;
    std::map<std::string, PendingCode> codes_;
};

// A new stand-in when HONUWARE_STAND_IN_SIGN_IN asks for one, else null.
std::shared_ptr<StandInIdentityProvider> MakeStandInIdentityProviderFromEnvironment();

}  // namespace Auth
