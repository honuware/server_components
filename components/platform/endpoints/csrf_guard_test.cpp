#include "csrf_guard.h"

#include <string>

#include <crow/http_request.h>
#include <crow/http_response.h>
#include <crow/common.h>
#include <gtest/gtest.h>

// Phase 4.2 of the security review.
//
// The CsrfGuard middleware is unit-testable in isolation: construct
// one, hand it a synthesized crow::request and crow::response, and
// observe whether before_handle calls res.end(). This is the same
// shape cloudfront_origin_guard_test.cpp uses.
//
// Coverage:
//   - Enabled by default; SetEnabled toggles the gate.
//   - GET / HEAD / OPTIONS bypass.
//   - Bootstrap paths (/api/login, /api/register, /api/remember,
//     /api/verify, /api/forgot_password, /api/reset_password) bypass —
//     including with a query string.
//   - An app's own token-free route (AllowWithoutToken) bypasses, by
//     exact path; nothing else does.
//   - Missing csrft cookie → 403 with the right JSON body.
//   - Missing X-CSRF-Token header → 403.
//   - Mismatched cookie / header → 403.
//   - Matching cookie / header → pass.
//   - Whitespace-tolerant cookie parsing.

namespace Endpoints {
namespace {

crow::request MakeReq(crow::HTTPMethod method, const std::string& url) {
    crow::request req;
    req.method = method;
    req.url = url;
    return req;
}

void AddHeader(crow::request& req, const std::string& name,
               const std::string& value) {
    req.add_header(name, value);
}

// Returns true when before_handle ended the response (i.e. the
// guard rejected). Crow's response::is_completed() reflects the
// res.end() call.
bool WasRejected(const crow::response& res) {
    return res.is_completed();
}

// ---------- Toggle / default state ----------

TEST(CsrfGuardTest, EnabledByDefault) {
    CsrfGuard guard;
    EXPECT_TRUE(guard.IsEnabled());
}

TEST(CsrfGuardTest, SetEnabledTogglesActivation) {
    CsrfGuard guard;
    guard.SetEnabled(false);
    EXPECT_FALSE(guard.IsEnabled());
    guard.SetEnabled(true);
    EXPECT_TRUE(guard.IsEnabled());
}

TEST(CsrfGuardTest, DisabledLetsEveryRequestThrough) {
    CsrfGuard guard;
    guard.SetEnabled(false);

    auto req = MakeReq(crow::HTTPMethod::Post, "/api/some_state_change");
    // No cookies, no header — would normally be rejected.
    crow::response res;
    CsrfGuard::context ctx;
    guard.before_handle(req, res, ctx);

    EXPECT_FALSE(WasRejected(res));
}

// ---------- Method-based bypass ----------

TEST(CsrfGuardTest, GetRequestBypasses) {
    CsrfGuard guard;  // enabled
    auto req = MakeReq(crow::HTTPMethod::Get, "/api/me");
    crow::response res;
    CsrfGuard::context ctx;
    guard.before_handle(req, res, ctx);
    EXPECT_FALSE(WasRejected(res));
}

TEST(CsrfGuardTest, HeadRequestBypasses) {
    CsrfGuard guard;
    auto req = MakeReq(crow::HTTPMethod::Head, "/api/me");
    crow::response res;
    CsrfGuard::context ctx;
    guard.before_handle(req, res, ctx);
    EXPECT_FALSE(WasRejected(res));
}

TEST(CsrfGuardTest, OptionsRequestBypasses) {
    CsrfGuard guard;
    auto req = MakeReq(crow::HTTPMethod::Options, "/api/me");
    crow::response res;
    CsrfGuard::context ctx;
    guard.before_handle(req, res, ctx);
    EXPECT_FALSE(WasRejected(res));
}

// ---------- Bootstrap path bypass ----------

TEST(CsrfGuardTest, LoginPathBypasses) {
    CsrfGuard guard;
    auto req = MakeReq(crow::HTTPMethod::Post, "/api/login");
    crow::response res;
    CsrfGuard::context ctx;
    guard.before_handle(req, res, ctx);
    EXPECT_FALSE(WasRejected(res));
}

// Phase 13.2: Stripe's servers have no cookie; the webhook's signature is its
// authentication.
TEST(CsrfGuardTest, StripeWebhookPathBypasses) {
    CsrfGuard guard;
    auto req = MakeReq(crow::HTTPMethod::Post, "/api/stripe/webhook");
    crow::response res;
    CsrfGuard::context ctx;
    guard.before_handle(req, res, ctx);
    EXPECT_FALSE(WasRejected(res));
}

TEST(CsrfGuardTest, OtherStripePathsDoNotBypass) {
    CsrfGuard guard;
    auto req = MakeReq(crow::HTTPMethod::Post, "/api/stripe/anything_else");
    crow::response res;
    CsrfGuard::context ctx;
    guard.before_handle(req, res, ctx);
    EXPECT_TRUE(WasRejected(res));
}

// Phase 26: PayPal's and Authorize.Net's servers have no cookie either.
TEST(CsrfGuardTest, PayPalAndAuthorizeNetWebhookPathsBypass) {
    for (const char* path : {"/api/paypal/webhook", "/api/authorize_net/webhook"}) {
        CsrfGuard guard;
        auto req = MakeReq(crow::HTTPMethod::Post, path);
        crow::response res;
        CsrfGuard::context ctx;
        guard.before_handle(req, res, ctx);
        EXPECT_FALSE(WasRejected(res)) << path;
    }
}

TEST(CsrfGuardTest, OtherPayPalAndAuthorizeNetPathsDoNotBypass) {
    for (const char* path : {"/api/paypal/anything_else", "/api/authorize_net/anything_else", "/api/paypal"}) {
        CsrfGuard guard;
        auto req = MakeReq(crow::HTTPMethod::Post, path);
        crow::response res;
        CsrfGuard::context ctx;
        guard.before_handle(req, res, ctx);
        EXPECT_TRUE(WasRejected(res)) << path;
    }
}

TEST(CsrfGuardTest, RegisterPathBypasses) {
    CsrfGuard guard;
    auto req = MakeReq(crow::HTTPMethod::Post, "/api/register");
    crow::response res;
    CsrfGuard::context ctx;
    guard.before_handle(req, res, ctx);
    EXPECT_FALSE(WasRejected(res));
}

TEST(CsrfGuardTest, RememberPathBypasses) {
    CsrfGuard guard;
    auto req = MakeReq(crow::HTTPMethod::Post, "/api/remember");
    crow::response res;
    CsrfGuard::context ctx;
    guard.before_handle(req, res, ctx);
    EXPECT_FALSE(WasRejected(res));
}

TEST(CsrfGuardTest, VerifyPathBypasses) {
    CsrfGuard guard;
    auto req = MakeReq(crow::HTTPMethod::Post, "/api/verify");
    crow::response res;
    CsrfGuard::context ctx;
    guard.before_handle(req, res, ctx);
    EXPECT_FALSE(WasRejected(res));
}

// Finishing website Phase 11: someone who forgot their password has no
// session and so no csrft cookie. Without these two exemptions every
// forgot-password request from the SPA would be refused 403.
TEST(CsrfGuardTest, ForgotPasswordPathBypasses) {
    CsrfGuard guard;
    auto req = MakeReq(crow::HTTPMethod::Post, "/api/forgot_password");
    crow::response res;
    CsrfGuard::context ctx;
    guard.before_handle(req, res, ctx);
    EXPECT_FALSE(WasRejected(res));
}

TEST(CsrfGuardTest, ResetPasswordPathBypasses) {
    CsrfGuard guard;
    auto req = MakeReq(crow::HTTPMethod::Post, "/api/reset_password");
    crow::response res;
    CsrfGuard::context ctx;
    guard.before_handle(req, res, ctx);
    EXPECT_FALSE(WasRejected(res));
}

// Security finding S3: the email-change link may be opened in a browser that
// has never signed in, so it has no csrft cookie either.
TEST(CsrfGuardTest, ConfirmEmailChangePathBypasses) {
    CsrfGuard guard;
    auto req = MakeReq(crow::HTTPMethod::Post, "/api/confirm_email_change");
    crow::response res;
    CsrfGuard::context ctx;
    guard.before_handle(req, res, ctx);
    EXPECT_FALSE(WasRejected(res));
}

// VAMP Phase 22.5: the person finishing a Google or Microsoft sign-in has no
// session yet, so no csrft cookie; the stand-in's token swap is the server
// calling itself, with no cookies at all.
TEST(CsrfGuardTest, ExternalSignInFinishAndTheStandInTokenPathsBypass) {
    for (const char* path : {
             "/api/external_sign_in/finish",
             "/api/stand_in_idp/google/token",
             "/api/stand_in_idp/microsoft/token" }) {
        CsrfGuard guard;
        auto req = MakeReq(crow::HTTPMethod::Post, path);
        crow::response res;
        CsrfGuard::context ctx;
        guard.before_handle(req, res, ctx);
        EXPECT_FALSE(WasRejected(res)) << path;
    }
}

// Removing a linked sign-in is a signed-in change: it needs the token.
TEST(CsrfGuardTest, RemovingALinkedSignInStillNeedsTheToken) {
    CsrfGuard guard;
    auto req = MakeReq(crow::HTTPMethod::Post, "/api/external_logins/remove");
    crow::response res;
    CsrfGuard::context ctx;
    guard.before_handle(req, res, ctx);
    EXPECT_TRUE(WasRejected(res));
}

// Helpdesk Phase 12: a signed-out visitor has no csrft cookie. The signed-in
// helpdesk's POSTs still need the token.
TEST(CsrfGuardTest, TheAssistantsVisitorPathsBypassAndItsOthersDont) {
    const auto rejected = [](const std::string& path) {
        CsrfGuard guard;
        auto req = MakeReq(crow::HTTPMethod::Post, path);
        crow::response res;
        CsrfGuard::context ctx;
        guard.before_handle(req, res, ctx);
        return WasRejected(res);
    };
    for (const char* path : { "notice", "conversations", "messages", "feedback", "end" }) {
        EXPECT_FALSE(rejected("/api/visitor_assistant/" + std::string(path))) << path;
    }
    EXPECT_TRUE(rejected("/api/visitor_assistant/conversations/1"));
    for (const char* path : { "notice", "conversations", "conversations/1/messages",
             "messages/1/feedback" }) {
        EXPECT_TRUE(rejected("/api/assistant/" + std::string(path))) << path;
    }
}

TEST(CsrfGuardTest, BootstrapPathWithQueryStringStillBypasses) {
    CsrfGuard guard;
    auto req = MakeReq(crow::HTTPMethod::Post, "/api/login?next=/account");
    crow::response res;
    CsrfGuard::context ctx;
    guard.before_handle(req, res, ctx);
    EXPECT_FALSE(WasRejected(res));
}

// Sanity: a path that *contains* a bootstrap name as a substring is
// NOT exempt. Otherwise an attacker could craft `/api/login_evil`
// and slip through.
TEST(CsrfGuardTest, BootstrapPrefixIsExactMatchOnly) {
    CsrfGuard guard;
    auto req = MakeReq(crow::HTTPMethod::Post, "/api/login_evil");
    crow::response res;
    CsrfGuard::context ctx;
    guard.before_handle(req, res, ctx);
    EXPECT_TRUE(WasRejected(res))
        << "/api/login_evil must NOT be treated as a bootstrap path";
}

// ---------- An app's own token-free routes ----------

// CommunityFinder's photo-removal request is posted by visitors who have
// never signed in, so they carry no csrft cookie.
TEST(CsrfGuardTest, AnAppCanLetOneOfItsRoutesThroughWithoutAToken) {
    CsrfGuard guard;
    guard.AllowWithoutToken("/api/photo_removal_requests");
    EXPECT_TRUE(guard.IsAllowedWithoutToken("/api/photo_removal_requests"));

    for (const char* url : {"/api/photo_removal_requests",
                            "/api/photo_removal_requests?from=gallery"}) {
        auto req = MakeReq(crow::HTTPMethod::Post, url);
        crow::response res;
        CsrfGuard::context ctx;
        guard.before_handle(req, res, ctx);
        EXPECT_FALSE(WasRejected(res)) << url;
    }
}

TEST(CsrfGuardTest, AnAppsTokenFreeRouteIsAnExactMatchAndNoOtherRouteGetsThrough) {
    CsrfGuard guard;
    guard.AllowWithoutToken("/api/photo_removal_requests");
    for (const char* url : {"/api/photo_removal_requests_evil",
                            "/api/photo_removal_requests/1",
                            "/api/photo_removal",
                            "/api/some_state_change"}) {
        auto req = MakeReq(crow::HTTPMethod::Post, url);
        crow::response res;
        CsrfGuard::context ctx;
        guard.before_handle(req, res, ctx);
        EXPECT_TRUE(WasRejected(res)) << url;
        EXPECT_EQ(res.code, 403) << url;
    }
}

TEST(CsrfGuardTest, NothingIsTokenFreeUntilAnAppSaysSoAndSayingItTwiceIsHarmless) {
    CsrfGuard guard;
    EXPECT_FALSE(guard.IsAllowedWithoutToken("/api/photo_removal_requests"));
    // A query string on the registered path is dropped, as it is on a request.
    guard.AllowWithoutToken("/api/photo_removal_requests?ignored=1");
    guard.AllowWithoutToken("/api/photo_removal_requests");
    EXPECT_TRUE(guard.IsAllowedWithoutToken("/api/photo_removal_requests"));
    EXPECT_FALSE(guard.IsAllowedWithoutToken("/api/other"));
    // A bootstrap path is let through by its own rule, not this list.
    EXPECT_FALSE(guard.IsAllowedWithoutToken("/api/login"));
}

// ---------- Token enforcement ----------

TEST(CsrfGuardTest, MissingCookieAndHeaderRejected) {
    CsrfGuard guard;
    auto req = MakeReq(crow::HTTPMethod::Post, "/api/some_state_change");
    crow::response res;
    CsrfGuard::context ctx;
    guard.before_handle(req, res, ctx);

    EXPECT_TRUE(WasRejected(res));
    EXPECT_EQ(res.code, 403);
    EXPECT_EQ(res.get_header_value("Content-Type"), "application/json");
    EXPECT_NE(res.body.find("csrf_token_missing_or_invalid"), std::string::npos);
}

TEST(CsrfGuardTest, MissingHeaderRejected) {
    CsrfGuard guard;
    auto req = MakeReq(crow::HTTPMethod::Post, "/api/some_state_change");
    AddHeader(req, "Cookie", "csrft=abcdef");
    crow::response res;
    CsrfGuard::context ctx;
    guard.before_handle(req, res, ctx);

    EXPECT_TRUE(WasRejected(res));
    EXPECT_EQ(res.code, 403);
}

TEST(CsrfGuardTest, MissingCookieRejected) {
    CsrfGuard guard;
    auto req = MakeReq(crow::HTTPMethod::Post, "/api/some_state_change");
    AddHeader(req, "X-CSRF-Token", "abcdef");
    crow::response res;
    CsrfGuard::context ctx;
    guard.before_handle(req, res, ctx);

    EXPECT_TRUE(WasRejected(res));
    EXPECT_EQ(res.code, 403);
}

TEST(CsrfGuardTest, MismatchedCookieAndHeaderRejected) {
    CsrfGuard guard;
    auto req = MakeReq(crow::HTTPMethod::Post, "/api/some_state_change");
    AddHeader(req, "Cookie", "csrft=cookie-value");
    AddHeader(req, "X-CSRF-Token", "header-value");
    crow::response res;
    CsrfGuard::context ctx;
    guard.before_handle(req, res, ctx);

    EXPECT_TRUE(WasRejected(res));
    EXPECT_EQ(res.code, 403);
}

TEST(CsrfGuardTest, MatchingCookieAndHeaderAllowed) {
    CsrfGuard guard;
    auto req = MakeReq(crow::HTTPMethod::Post, "/api/some_state_change");
    AddHeader(req, "Cookie", "csrft=match-this-token");
    AddHeader(req, "X-CSRF-Token", "match-this-token");
    crow::response res;
    CsrfGuard::context ctx;
    guard.before_handle(req, res, ctx);

    EXPECT_FALSE(WasRejected(res));
}

// PUT/PATCH/DELETE go through the same gate as POST.
TEST(CsrfGuardTest, PutWithoutTokenRejected) {
    CsrfGuard guard;
    auto req = MakeReq(crow::HTTPMethod::Put, "/api/some_state_change");
    crow::response res;
    CsrfGuard::context ctx;
    guard.before_handle(req, res, ctx);
    EXPECT_TRUE(WasRejected(res));
    EXPECT_EQ(res.code, 403);
}

TEST(CsrfGuardTest, PatchWithoutTokenRejected) {
    CsrfGuard guard;
    auto req = MakeReq(crow::HTTPMethod::Patch, "/api/some_state_change");
    crow::response res;
    CsrfGuard::context ctx;
    guard.before_handle(req, res, ctx);
    EXPECT_TRUE(WasRejected(res));
    EXPECT_EQ(res.code, 403);
}

TEST(CsrfGuardTest, DeleteWithoutTokenRejected) {
    CsrfGuard guard;
    auto req = MakeReq(crow::HTTPMethod::Delete, "/api/some_state_change");
    crow::response res;
    CsrfGuard::context ctx;
    guard.before_handle(req, res, ctx);
    EXPECT_TRUE(WasRejected(res));
    EXPECT_EQ(res.code, 403);
}

// ---------- Cookie-header parsing edge cases ----------

// The Cookie header concatenates name=value pairs with `; `. The csrft
// cookie may sit anywhere in that header. Walk through the realistic
// cases to lock the parser against drift.
TEST(CsrfGuardTest, CookieHeaderWithMultiplePairs) {
    CsrfGuard guard;
    auto req = MakeReq(crow::HTTPMethod::Post, "/api/some_state_change");
    AddHeader(req, "Cookie",
        "session_token=abc; csrft=match-this-token; device_token=def");
    AddHeader(req, "X-CSRF-Token", "match-this-token");
    crow::response res;
    CsrfGuard::context ctx;
    guard.before_handle(req, res, ctx);
    EXPECT_FALSE(WasRejected(res));
}

TEST(CsrfGuardTest, CookieHeaderWithoutCsrftPair) {
    CsrfGuard guard;
    auto req = MakeReq(crow::HTTPMethod::Post, "/api/some_state_change");
    AddHeader(req, "Cookie", "session_token=abc; device_token=def");
    AddHeader(req, "X-CSRF-Token", "any-value");
    crow::response res;
    CsrfGuard::context ctx;
    guard.before_handle(req, res, ctx);
    EXPECT_TRUE(WasRejected(res))
        << "csrft missing from Cookie header must be a rejection";
}

TEST(CsrfGuardTest, CookieHeaderWithCsrftAtEndNoTrailingSemicolon) {
    CsrfGuard guard;
    auto req = MakeReq(crow::HTTPMethod::Post, "/api/some_state_change");
    AddHeader(req, "Cookie", "session_token=abc; csrft=tail-token");
    AddHeader(req, "X-CSRF-Token", "tail-token");
    crow::response res;
    CsrfGuard::context ctx;
    guard.before_handle(req, res, ctx);
    EXPECT_FALSE(WasRejected(res));
}

// Empty cookie value (`csrft=`) must be treated as absent — never as
// a successful match against an empty header. ConstantTimeEqual on
// two empty strings would technically be true, so the guard's
// "csrft.empty() OR presented.empty()" short-circuit is the
// load-bearing line. Cover it explicitly.
TEST(CsrfGuardTest, EmptyCsrftCookieValueRejectedEvenWithEmptyHeader) {
    CsrfGuard guard;
    auto req = MakeReq(crow::HTTPMethod::Post, "/api/some_state_change");
    AddHeader(req, "Cookie", "csrft=");
    AddHeader(req, "X-CSRF-Token", "");
    crow::response res;
    CsrfGuard::context ctx;
    guard.before_handle(req, res, ctx);
    EXPECT_TRUE(WasRejected(res))
        << "Empty csrft cookie + empty header is not a valid match";
}

// Multi-tenant Phase 12: the one-time token is the credential, and there is no
// csrft cookie yet. The console's own routes are guarded like any other.
TEST(CsrfGuardTest, ASupportLinksTokenIsSwappedWithoutACsrfTokenAndNoConsoleRouteIs) {
    CsrfGuard guard;
    for (const auto& [url, allowed] : {std::pair<const char*, bool>{"/api/support/sign_in", true},
             {"/api/support/sign_in/x", false}, {"/api/platform/support_sign_ins", false},
             {"/api/platform/console/check", false}}) {
        auto req = MakeReq(crow::HTTPMethod::Post, url);
        crow::response res;
        CsrfGuard::context ctx;
        guard.before_handle(req, res, ctx);
        EXPECT_EQ(WasRejected(res), !allowed) << url;
    }
}

}  // namespace
}  // namespace Endpoints
