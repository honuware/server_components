#pragma once

#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "util/http/http_client.h"

namespace Scheduler {

// Authenticated HTTP client for calling the web server's admin endpoints.
//
// Wraps Http::HttpClient and adds session-cookie semantics:
//   - Login() caches the credentials and parses Set-Cookie from the response.
//   - CallEndpoint() attaches the stored cookies via a Cookie: header, and on a
//     state-changing method (POST/PUT/PATCH/DELETE) echoes the csrft cookie in
//     an X-CSRF-Token header, as the SPA does, so the server's CsrfGuard
//     accepts it.
//   - On 401, CallEndpoint() clears the cookies, re-invokes Login() with the
//     cached credentials, and retries the original request once.
//   - When the last sign-in failed there are no cookies, and CallEndpoint()
//     signs in before it asks. It can't wait for a 401: CsrfGuard answers a
//     POST that has no csrft cookie with 403, before anything looks at the
//     session, so one failed sign-in used to stop every job until a restart.
//
// Cookie parsing here is intentionally minimal (single origin, no full RFC
// 6265): we extract name=value before the first ';' from each Set-Cookie
// header and store name → value. That's enough for the helper, which only
// ever talks to one origin. It needs BOTH cookies /api/login sets: the
// session cookie and csrft. Until Finishing website Phase 4.4 only the last
// Set-Cookie survived, csrft was lost, and CsrfGuard refused every scheduled
// job with 403 from 10/8/2026.
class ApiClient {
public:
    // loginHeaders are attached to the POST /api/login request (and to every
    // re-login on the 401-retry path). Multi-tenancy needs this: in control mode
    // the server resolves which tenant database to authenticate against from the
    // X-Honuware-Site request header, and the tenant-resolution guard rejects a
    // header-less /api/login. Each per-tenant ApiClient therefore logs in with
    // that tenant's site header (plus any deployment-wide header such as the
    // origin secret). Empty for the single-tenant deployment — then Login behaves
    // exactly as before.
    ApiClient(
        Http::HttpClientPtr httpClient,
        std::string baseUrl,
        std::vector<std::pair<std::string, std::string>> loginHeaders = {});

    // Authenticates against POST /api/login. On 200, parses Set-Cookie
    // headers from the response, stores name=value pairs internally, and
    // caches the credentials for use in CallEndpoint's 401-retry path. The
    // client's loginHeaders (see the constructor) are attached to the request.
    // Returns true on a 200 response, false otherwise. After a failure (or an
    // exception from the HTTP client) the client has no cookies but keeps the
    // credentials, so the next CallEndpoint signs in again.
    bool Login(std::string_view email, std::string_view password);

    // Performs an authenticated HTTP call to baseUrl + path. Attaches a
    // Cookie: header built from the stored cookies, plus X-CSRF-Token (the
    // csrft cookie's value) on POST/PUT/PATCH/DELETE. If the response is 401
    // and credentials have been cached, clears the cookies, calls Login()
    // again, and retries the original request once. The retried response
    // is returned regardless of status — the caller decides what to do.
    //
    // With credentials but no cookies (the last sign-in failed), it signs in
    // first. If that fails too, the request isn't sent and the sign-in's own
    // response is returned; the next call tries again. A call signs in at most
    // once, so a 401 straight after signing in is returned as it is.
    //
    // method:       "GET", "POST", "PUT", "DELETE", "PATCH"
    // path:         path beginning with "/", e.g. "/api/admin/run_billing"
    // body:         request body (sent as-is); should be JSON for POST/PUT/PATCH
    // extraHeaders: additional request headers applied on top of the engine's
    //               Content-Type/Cookie handling. A header named here overrides
    //               an engine-set one of the same name. Carried across the
    //               401-retry so the retried request is identical.
    Http::HttpResponse CallEndpoint(
        std::string_view method,
        std::string_view path,
        std::string_view body = "",
        const std::vector<std::pair<std::string, std::string>>& extraHeaders = {});

    // Inspection helpers — primarily for tests.
    size_t GetCookieCount() const { return cookies_.size(); }
    bool HasCookie(std::string_view name) const;
    std::string GetCookieValue(std::string_view name) const;

private:
    // Builds an absolute URL by joining baseUrl_ and the supplied path,
    // trimming any redundant slash between them.
    std::string BuildUrl(std::string_view path) const;

    // Whether Login() has been called, so there is something to sign in with.
    bool HasCredentials() const { return !email_.empty() && !password_.empty(); }

    // Login()'s work, returning the server's response: 200 when signed in.
    Http::HttpResponse SignIn(
        std::string_view emailView, std::string_view passwordView);

    // Parses a Set-Cookie header value (name=value plus optional attributes)
    // and stores name → value. Anything after the first ';' is discarded.
    void StoreSetCookie(std::string_view setCookieValue);

    // Builds the Cookie: header value from cookies_, e.g. "k1=v1; k2=v2".
    // Returns an empty string when no cookies are stored.
    std::string BuildCookieHeader() const;

    // Stores every cookie the response sets: each entry of
    // response.setCookies (every Set-Cookie, in order), plus a "Set-Cookie" /
    // "set-cookie" entry in response.headers for a client that only fills the
    // header map. The map keeps one value per name, so it alone would lose all
    // but the last Set-Cookie.
    void HarvestSetCookies(const Http::HttpResponse& response);

    // Performs a single Execute() with cookies (and, on a state-changing
    // method, the X-CSRF-Token header) attached and request
    // body/method/headers populated. No retry semantics.
    Http::HttpResponse ExecuteOnce(
        std::string_view method,
        std::string_view path,
        std::string_view body,
        const std::vector<std::pair<std::string, std::string>>& extraHeaders) const;

    Http::HttpClientPtr httpClient_;
    std::string baseUrl_;
    std::string email_;
    std::string password_;
    // Attached to every /api/login request (initial + 401-retry re-login).
    std::vector<std::pair<std::string, std::string>> loginHeaders_;
    std::map<std::string, std::string> cookies_;
};

using ApiClientPtr = std::shared_ptr<ApiClient>;

}  // namespace Scheduler
