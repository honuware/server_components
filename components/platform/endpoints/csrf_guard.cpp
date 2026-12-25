#include "csrf_guard.h"

#include <array>
#include <string>
#include <string_view>

#include <crow/common.h>

#include "business_logic/auth/auth_helper.h"
#include "util/logging.h"

namespace Endpoints {
namespace {

constexpr std::string_view kCsrfCookieName = "csrft";
constexpr std::string_view kCsrfHeaderName = "X-CSRF-Token";

// Bootstrap endpoints that set the csrft cookie on the response.
// They cannot require it on the request — there is no prior session.
//
// Finishing website Phase 11: the two forgot-password endpoints are used by
// someone who cannot sign in, so they have no cookie either. Exempting them
// is safe for the same reason as register/verify: a forged forgot_password
// can only mail a link to the address's own inbox (and is capped), and a
// forged reset_password would need the secret from that mail.
//
// Security finding S3: /api/confirm_email_change follows the link mailed to a
// member's new address, which may be opened in another browser, with no
// csrft cookie. It is safe for the same reason as reset_password: a forged
// one would need the secret from that mail.
//
// Phase 13.2: /api/stripe/webhook is called by Stripe's servers, which have no
// session and no cookie. It is authenticated by its Stripe-Signature (an HMAC
// of the body under the studio's webhook secret), which a forged request
// cannot produce, so the CSRF check has nothing left to add.
//
// VAMP Phase 22.5: /api/external_sign_in/finish swaps a one-time code for a
// session, so the person has no session and no csrft cookie yet. The code is
// the credential (it works once, for five minutes, on one site), and it works
// only alongside the HttpOnly browser binding cookie that /bind set in the
// browser that started its sign-in (Auth::NewBrowserBinding). That is what
// makes the exemption safe: a forged finish, or a code sent to someone else
// as a link, comes from a browser without that cookie (another site's POST
// leaves the Lax cookie off), so it finds no code, before any password is
// checked and before anything is linked or signed in. The stand-in
// provider's token routes are called by the server itself, with no cookies
// at all, and answer 404 unless a stand-in is registered (never in
// production).
//
// Phase 26: the same holds for /api/paypal/webhook (PayPal itself verifies the
// event's signature before we act on it) and /api/authorize_net/webhook (an
// HMAC-SHA512 of the body under the studio's signature key).
//
// Helpdesk Phase 12: the /api/visitor_assistant POSTs are for people who aren't
// signed in, and so have no csrft cookie. A forged one does nothing: the visitor
// is an HttpOnly, SameSite=Lax cookie, which another site's POST goes without,
// and the routes take only an application/json body, which another site's form
// can't send. They have no ids in their addresses, so that each is listed whole.
//
// Multi-tenant Phase 12: /api/support/sign_in swaps a one-time token for a session,
// so there is no session or csrft cookie yet. The token is the credential: 32
// random bytes that work once, for a minute, on one site, given only to an operator.
constexpr std::array<std::string_view, 19> kBootstrapPaths = {
    "/api/login",
    "/api/register",
    "/api/remember",
    "/api/verify",
    "/api/forgot_password",
    "/api/reset_password",
    "/api/confirm_email_change",
    "/api/stripe/webhook",
    "/api/external_sign_in/finish",
    "/api/stand_in_idp/google/token",
    "/api/stand_in_idp/microsoft/token",
    "/api/paypal/webhook",
    "/api/authorize_net/webhook",
    "/api/visitor_assistant/notice",
    "/api/visitor_assistant/conversations",
    "/api/visitor_assistant/messages",
    "/api/visitor_assistant/feedback",
    "/api/visitor_assistant/end",
    "/api/support/sign_in",
};

constexpr std::chrono::minutes kRejectLogThrottle{1};

constexpr std::string_view kForbiddenBody =
    R"({"error":"csrf_token_missing_or_invalid"})";

// Strip the query-string portion of a URL so the bootstrap allow-list
// can match the path exactly. Some Crow versions hand `req.url`
// without the query, but defending here keeps the allow-list robust.
std::string_view PathOnly(std::string_view url) {
    size_t q = url.find('?');
    if (q == std::string_view::npos) return url;
    return url.substr(0, q);
}

bool IsBootstrap(std::string_view url) {
    std::string_view path = PathOnly(url);
    for (auto p : kBootstrapPaths) {
        if (path == p) return true;
    }
    return false;
}

bool IsStateChanging(crow::HTTPMethod m) {
    // Windows pulls in `<windows.h>` (via libpqxx) which `#define DELETE`,
    // and Crow responds by omitting the entire SCREAMING_CASE half of
    // its HTTPMethod enum (POST/PUT/PATCH/etc.) Use the PascalCase
    // names that are always defined regardless of platform.
    return m == crow::HTTPMethod::Post
        || m == crow::HTTPMethod::Put
        || m == crow::HTTPMethod::Patch
        || m == crow::HTTPMethod::Delete;
}

// Trim leading and trailing ASCII whitespace.
std::string_view Trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) {
        s.remove_suffix(1);
    }
    return s;
}

// Pull a single named cookie out of a `Cookie:` header value. Cookies
// are joined with `; `; pairs are `name=value`. Returns "" when the
// named cookie isn't present.
std::string GetCookieValue(std::string_view header, std::string_view name) {
    size_t pos = 0;
    while (pos <= header.size()) {
        size_t semi = header.find(';', pos);
        std::string_view pair = header.substr(
            pos,
            semi == std::string_view::npos ? std::string_view::npos : semi - pos);
        pair = Trim(pair);
        size_t eq = pair.find('=');
        if (eq != std::string_view::npos) {
            std::string_view key = Trim(pair.substr(0, eq));
            if (key == name) {
                return std::string(Trim(pair.substr(eq + 1)));
            }
        }
        if (semi == std::string_view::npos) break;
        pos = semi + 1;
    }
    return "";
}

}  // namespace

CsrfGuard::CsrfGuard() = default;

void CsrfGuard::AllowWithoutToken(std::string_view path) {
    if (!IsAllowedWithoutToken(path)) {
        allowedWithoutToken_.emplace_back(PathOnly(path));
    }
}

bool CsrfGuard::IsAllowedWithoutToken(std::string_view url) const {
    std::string_view path = PathOnly(url);
    for (const std::string& allowed : allowedWithoutToken_) {
        if (path == allowed) return true;
    }
    return false;
}

void CsrfGuard::before_handle(
    crow::request& req,
    crow::response& res,
    context& /*ctx*/) {
    if (!enabled_) return;
    if (!IsStateChanging(req.method)) return;
    if (IsBootstrap(req.url)) return;
    if (IsAllowedWithoutToken(req.url)) return;

    std::string cookieHeader = req.get_header_value("Cookie");
    std::string csrft = GetCookieValue(cookieHeader, kCsrfCookieName);
    std::string presented = req.get_header_value(std::string(kCsrfHeaderName));

    bool ok = !csrft.empty()
        && !presented.empty()
        && Auth::AuthHelper::ConstantTimeEqual(csrft, presented);
    if (ok) return;

    {
        std::lock_guard<std::mutex> lock(logMutex_);
        auto now = std::chrono::steady_clock::now();
        if (lastRejectLog_.time_since_epoch().count() == 0
            || now - lastRejectLog_ >= kRejectLogThrottle) {
            lastRejectLog_ = now;
            const char* reason = csrft.empty()
                ? "csrft cookie missing"
                : (presented.empty()
                    ? "X-CSRF-Token header missing"
                    : "csrft cookie / X-CSRF-Token header mismatch");
            LogWarning()
                << "CsrfGuard rejected request: "
                << crow::method_name(req.method) << " "
                << PathOnly(req.url) << " ("
                << reason << "; further rejections suppressed for "
                << kRejectLogThrottle.count() << " min)\n";
        }
    }

    res.code = 403;
    res.set_header("Content-Type", "application/json");
    res.write(std::string(kForbiddenBody));
    res.end();
}

void CsrfGuard::after_handle(
    crow::request& /*req*/,
    crow::response& /*res*/,
    context& /*ctx*/) {
}

}  // namespace Endpoints
