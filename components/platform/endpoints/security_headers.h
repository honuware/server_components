#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <crow/http_request.h>
#include <crow/http_response.h>

#include "business_logic/branding/page_sources.h"
#include "util/payments/processor_settings.h"

// Phase 7.1 of the security review: SecurityHeaders middleware.
//
// Sets a baseline of HTTP response headers that browsers consult for
// cross-cutting defenses — content-sniffing, referrer leaks, framing,
// etc. The middleware runs on EVERY response (after_handle), so it
// covers static endpoints, error responses, and any future routes.
//
// HSTS and CSP only emit in prod mode (`Auth::ServerConfig::IsProdMode()`).
// HSTS over plain HTTP is a footgun — once a browser sees the header
// it refuses to talk to the host over HTTP for the next year. Dev
// machines on http://localhost would lock themselves out. CSP is
// noisy on dev (Angular live-reload uses inline scripts, etc.) and
// is best tuned per real-deploy.
//
// X-Content-Type-Options, Referrer-Policy, Permissions-Policy, and the
// Server banner override are emitted in EVERY mode — they're cheap and
// have no dev-mode side effects.
//
// Test integration: SetEnabled(false) flips the middleware to a
// no-op for tests that don't want the headers polluting their JSON
// assertions. EndpointTestHelper turns this off by default for the
// same reason it turns CsrfGuard off — to avoid retrofitting 100+
// pre-existing endpoint tests. The dedicated security_headers_test.cpp
// runs with the middleware enabled.
namespace Endpoints {

// `existing` (a Vary header's value, maybe empty) with `token` added, unless
// it is already listed (case-insensitive) or the value is `*`.
std::string AddToVary(std::string_view existing, std::string_view token);

// Phase 13.3: the Content-Security-Policy, with one payment processor's card
// form allowed in. `payment` empty gives the base policy, unchanged. Each
// source is added to its own directive only (a processor's script to
// script-src, its frames to frame-src, and so on), never to default-src, so
// letting Stripe in does not let it do anything else.
//
// `frameAncestors` is the other sites that may show the page in a frame. Empty
// (the default) means nobody may: `frame-ancestors 'none'`. A list, even one
// with nothing in it, lets our own pages frame it, and each https origin listed
// (`https://partner.example`). An entry that isn't written exactly as
// Util::NormalizeHttpsOrigin writes an origin is left out.
//
// `frameSources` are the app's own additions to frame-src (SetFrameSources,
// which has already checked them); a processor's frames come after them.
//
// `videoFilesFromOtherSites` adds a media-src that lets the page play a video or
// sound file from any https address (AllowVideoFilesFromOtherSites). Without it
// there is no media-src, and only our own files play.
//
// `appSources` and `siteSources` are where a page's styles and fonts come from,
// for style-src and font-src only: those every page of the app needs
// (SetStyleSources and SetFontSources, which have already checked them), and
// those of the studio's own fonts. A studio's entry that isn't written exactly
// as Util::NormalizeHttpsOrigin writes an origin is left out. A source that a
// processor, the app and the studio share is named once. With no font source at
// all there is no font-src, and only our own fonts load.
std::string BuildContentSecurityPolicy(
    const std::optional<Payments::CspSources>& payment,
    const std::optional<std::vector<std::string>>& frameAncestors = std::nullopt,
    const std::vector<std::string>& frameSources = {},
    bool videoFilesFromOtherSites = false,
    const Branding::PageSources& appSources = {},
    const Branding::PageSources& siteSources = {});

// True for a plain https origin: "https://", a host name and maybe a port, and
// nothing after it. A wildcard, a path (a lone "/" too), a space, a semicolon,
// a quote or a line break makes it something else.
bool IsPlainHttpsOrigin(std::string_view origin);

class SecurityHeaders {
public:
    struct context {
        // Set by the page route when it answers with a page: where that site's own
        // styles and fonts come from. Unset, the response isn't a page (the API, a
        // picture), and its policy allows no other site's styles or fonts but a
        // payment processor's.
        std::optional<Branding::PageSources> pageSources;
    };

    SecurityHeaders();

    void before_handle(crow::request& req, crow::response& res, context& ctx);
    void after_handle(crow::request& req, crow::response& res, context& ctx);

    // Defaults to true. EndpointTestHelper flips this to false so
    // the per-endpoint tests don't have to assert on or strip the
    // security headers. The dedicated test re-enables it.
    void SetEnabled(bool enabled) { enabled_ = enabled; }
    bool IsEnabled() const { return enabled_; }

    // App-supplied `Server` header value. Empty (the default) means the
    // framework emits no Server header at all — it is brand-specific, so the
    // app opts in at startup via
    //   webApp.GetApp().get_middleware<SecurityHeaders>().SetServerBanner(...)
    // keeping the middleware brand-free for the honuware extraction (Phase 3.2).
    void SetServerBanner(std::string banner) { serverBanner_ = std::move(banner); }
    const std::string& GetServerBanner() const { return serverBanner_; }

    // App-supplied `Permissions-Policy` header value, for an app with a page
    // that needs a browser feature the default turns off (a camera that scans
    // tickets, say):
    //   ...SetPermissionsPolicy("camera=(self), microphone=(), geolocation=()")
    // It replaces the default whole, so name every feature that should stay
    // off. Empty (the default) keeps camera, microphone and geolocation off on
    // every page. Set at startup, like SetServerBanner.
    void SetPermissionsPolicy(std::string policy) { permissionsPolicy_ = std::move(policy); }

    // Phase 13.3: which processor's card form this response's page may load.
    // The answer depends on the studio (each has its own processor and mode),
    // so it is asked per request. Unset (the default), or answering nothing,
    // the policy allows no payment processor at all.
    using PaymentSourcesProvider =
        std::function<std::optional<Payments::CspSources>(const crow::request&)>;
    void SetPaymentSourcesProvider(PaymentSourcesProvider provider) {
        paymentSourcesProvider_ = std::move(provider);
    }

    // Which other sites may show this response's page in a frame, as origins.
    // The app answers for the pages it means to be framed and answers nothing
    // for the rest. Like the payment sources it is asked per request, and only
    // in production mode, the only mode with a policy. Unset (the default),
    // answering nothing or throwing, nobody may frame the page.
    //
    // A response it answers a list for is sent without its ETag, so that no
    // shared cache keeps the page, and with it an old list, by revalidating it.
    using FrameAncestorsProvider =
        std::function<std::optional<std::vector<std::string>>(const crow::request&)>;
    void SetFrameAncestorsProvider(FrameAncestorsProvider provider) {
        frameAncestorsProvider_ = std::move(provider);
    }
    // The origins this app's pages may show in a frame (a video player's), on
    // top of the framework's own. Called once, at startup, before the server
    // takes requests:
    //   webApp.GetApp().get_middleware<SecurityHeaders>().SetFrameSources(
    //       {"https://www.youtube-nocookie.com", "https://player.vimeo.com"});
    // Throws std::invalid_argument, and changes nothing, if any of them isn't
    // IsPlainHttpsOrigin. Not a studio setting: a wrong one weakens the policy
    // for everybody.
    void SetFrameSources(std::vector<std::string> origins);

    // The origins that every page of this app loads a stylesheet or a font from,
    // whatever fonts the studio has chosen (an icon font's, say). The studio's own
    // are added by the page route and needn't be here. A stylesheet's fonts often
    // come from another origin, so name both:
    //   auto& headers = webApp.GetApp().get_middleware<SecurityHeaders>();
    //   headers.SetStyleSources({"https://fonts.googleapis.com"});
    //   headers.SetFontSources({"https://fonts.gstatic.com"});
    // Called at startup, and refuses what SetFrameSources refuses, as it does.
    void SetStyleSources(std::vector<std::string> origins);
    void SetFontSources(std::vector<std::string> origins);

    // Lets this app's pages play a video file kept on any other site, over https.
    // Any site, because the people who run the studio paste the file's address
    // and it can be anywhere. RegisterVideoEndpoints() calls this for an app with
    // the video catalog; an app that plays such files without it calls this once,
    // at startup, before the server takes requests. Off by default.
    void AllowVideoFilesFromOtherSites() { videoFilesFromOtherSites_ = true; }

private:
    bool enabled_ = true;
    std::vector<std::string> frameSources_;
    Branding::PageSources appSources_;
    bool videoFilesFromOtherSites_ = false;
    std::string serverBanner_;
    std::string permissionsPolicy_;
    PaymentSourcesProvider paymentSourcesProvider_;
    FrameAncestorsProvider frameAncestorsProvider_;
};

}  // namespace Endpoints
