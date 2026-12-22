#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "business_logic/auth/id_token_verifier.h"
#include "business_logic/auth/stand_in_identity_provider.h"
#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction_provider.h"
#include "util/http/http_client.h"
#include "util/secrets/secrets_helper.h"

namespace Auth {

// A site's database and secrets: the platform's own, or a studio's.
struct SignInSite {
    std::string siteKey;
    TransactionProviderPtr transactionProvider;
    DatabaseHelper databaseHelper;
    Secrets::SecretsHelperPtr secrets;
};

// Finds a studio by its site key; empty when there is none (or it is suspended).
using StudioLookup = std::function<std::optional<SignInSite>(std::string_view siteKey)>;

struct ExternalSignInStart {
    bool ok = false;
    // Where to send the browser: the provider's sign-in page.
    std::string redirectUrl;
    // The signed state cookie's value, to be set on the browser.
    std::string stateCookie;
    // Why not, for the log. The browser is told only that it didn't work.
    std::string error;
};

struct ExternalSignInReturn {
    bool ok = false;
    // Where to send the browser: back to the studio, with a code (ok) or an
    // error word (a failure after the studio was known).
    std::string redirectUrl;
    // When the studio isn't known (no cookie, a forged one), there is nowhere
    // to send the browser: the caller answers 400.
    bool studioKnown = false;
    std::string error;
};

// VAMP Phase 22.3: the shared sign-in address. Google allows a project only
// ten domains, so every studio signs in through ONE address on the platform's
// domain; the same server program serves it, as a reserved platform site.
//
//   Bind    first, on the studio's own address: a random value in an HttpOnly
//           cookie there, whose hash the studio's page sends to Start (see
//           NewBrowserBinding). It ties the one-time code to this browser.
//   Start   the studio's page sends the person here with a provider, the
//           studio's site and the binding's hash. The studio must exist and
//           have that provider on.
//           The person is sent on to Google or Microsoft with a `state`, a
//           `nonce` and a PKCE challenge, whose secrets sit in a short-lived
//           signed cookie on THIS address (nothing about the sign-in is in the
//           studio's cookies, and no cookie crosses domains).
//   Return  the provider sends the person back here. The `state` must match
//           the cookie's; the code is swapped for an ID token, server to
//           server, with PKCE; the token is checked (IdTokenVerifier); a
//           one-time code is written into the STUDIO's own database, under
//           the code and the binding's hash together; and the person is sent
//           to the studio's site with that code.
//   Finish  is the studio's own server's (ExternalLoginLinker): the code is
//           swapped for its usual session. It works once, for five minutes,
//           only on the site it was made for, and only in the browser that
//           holds the binding cookie.
class ExternalSignInHelper {
public:
    static constexpr int64_t kStateLifetimeSeconds = 10 * 60;
    static constexpr int64_t kCodeLifetimeUs = 5LL * 60LL * 1000000LL;
    static constexpr const char* kReturnPath = "/api/external_sign_in/return";
    static constexpr const char* kStateCookieName = "external_sign_in_state";
    // The studio's cookie holding the browser binding (NewBrowserBinding).
    static constexpr const char* kBrowserBindingCookieName = "external_sign_in_browser";
    // Long enough for a whole sign-in: the state's lifetime, then the code's.
    static constexpr int64_t kBrowserBindingLifetimeUs =
        kStateLifetimeSeconds * 1000000LL + kCodeLifetimeUs;
    // The studio's page that swaps the code (an Angular route, in the studio's UI).
    static constexpr const char* kStudioFinishPath = "/external-sign-in";

    // `standIn`, when given, replaces the providers' own addresses with the
    // stand-in's routes on the shared address (tests and walkthroughs).
    ExternalSignInHelper(
        Http::HttpClientPtr httpClient,
        std::shared_ptr<StandInIdentityProvider> standIn = nullptr);
    ExternalSignInHelper(const ExternalSignInHelper&) = delete;
    ExternalSignInHelper& operator=(const ExternalSignInHelper&) = delete;

    static bool IsKnownProvider(std::string_view provider);

    // The providers a studio has turned on, from its `external_sign_in`
    // setting: "off" (or anything unrecognised) none, "google", "microsoft",
    // or "both".
    static std::vector<std::string> ProvidersFromSetting(std::string_view setting);
    std::vector<std::string> EnabledProviders(const SignInSite& studio) const;

    // `browserBindingHash` is HashBrowserBinding of the browser's binding
    // cookie on the studio's address. Start refuses without a well-formed one.
    ExternalSignInStart Start(
        const SignInSite& platform,
        const StudioLookup& findStudio,
        std::string_view provider,
        std::string_view siteKey,
        std::string_view browserBindingHash);

    // `stateCookie` is the cookie's value (empty when absent); `query` the
    // query the provider sent the browser back with.
    ExternalSignInReturn Return(
        const SignInSite& platform,
        const StudioLookup& findStudio,
        std::string_view stateCookie,
        const std::map<std::string, std::string>& query);

private:
    struct ProviderEndpoints {
        std::string authorizeUrl;
        std::string tokenUrl;
        std::string keysUrl;
        std::string issuer;
        std::vector<std::string> alternateIssuers;
        std::string scope;
        std::string clientId;
        std::string clientSecret;
        std::string redirectUri;
    };

    // The endpoints and the platform's credentials for a provider. Throws
    // std::runtime_error naming what isn't set up.
    ProviderEndpoints EndpointsFor(
        const SignInSite& platform, std::string_view provider) const;
    // The key that signs the state cookie, made at random the first time.
    std::string StateCookieKey(Transaction& transaction, const SignInSite& platform) const;
    IdTokenVerifier& VerifierFor(const std::string& keysUrl);

    Http::HttpClientPtr httpClient_;
    std::shared_ptr<StandInIdentityProvider> standIn_;
    std::mutex verifiersMutex_;
    std::map<std::string, std::unique_ptr<IdTokenVerifier>> verifiers_;
};

}  // namespace Auth
