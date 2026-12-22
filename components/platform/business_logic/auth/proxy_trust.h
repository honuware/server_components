#pragma once

#include <string>

#include <crow.h>

// Reverse-proxy awareness for the C++ server.
//
// The CloudFront-fronted EC2 deploy runs Crow on plain HTTP at port 80.
// Viewer ↔ CloudFront is HTTPS; CloudFront ↔ EC2 is HTTP. From Crow's
// perspective every request appears to come over HTTP from a CloudFront
// edge IP, which is *not* the real viewer's address or scheme.
//
// CloudFront forwards the original viewer scheme + IP via these headers:
//   X-Forwarded-Proto   "https" or "http"
//   X-Forwarded-For     "<whatever the viewer sent>, <original-viewer-ip>"
//
// CloudFront APPENDS the viewer's address to any X-Forwarded-For the
// viewer sent, so only the right-hand end of the list is CloudFront's
// own word; the entries before it are whatever the caller wrote.
//
// Trusting these headers blindly would let any caller hitting the EC2 IP
// directly (bypassing CloudFront) spoof the viewer scheme/IP. Phase 1.7's
// CloudFrontOriginGuard middleware will 403 those direct-origin requests,
// but until then — and as a defense-in-depth thereafter — these helpers
// only consult the forwarded headers when the operator has explicitly
// opted in via the HONUWARE_TRUST_PROXY env var (legacy fallback:
// KNOTTYYOGA_TRUST_PROXY).
//
// Note on cookies: today's cookie code (session.cpp) sets `Secure` based
// on `ServerConfig::IsProdMode()`, not on the request scheme. So the
// `Secure` decision works correctly for the CloudFront deploy without
// consulting these helpers at all. The helpers exist for future callers
// that need the *viewer*'s scheme/IP — request logging, HSTS preload
// checks, abuse-detection by client IP, etc.
namespace Auth {

// Reads HONUWARE_TRUST_PROXY (legacy fallback: KNOTTYYOGA_TRUST_PROXY). True
// when the value is "1" or "true" (case-insensitive). Anything else (unset,
// "0", "false") is not trusted.
bool ProxyTrustEnabled();

// When the proxy is trusted and the request carries X-Forwarded-Proto,
// returns that header's value (typically "https" when CloudFront fronts
// the EC2). When not trusted or the header is missing, returns the empty
// string — indicating "we don't know what scheme the viewer used".
std::string ResolveViewerScheme(const crow::request& req);

// HONUWARE_TRUSTED_PROXY_HOPS: how many proxies of our own each request
// passes through before it reaches this server, each appending the
// address it saw to X-Forwarded-For. 1 (the default) is CloudFront
// straight to the server; a load balancer between them makes it 2.
inline constexpr const char* kTrustedProxyHopsEnvVar = "HONUWARE_TRUSTED_PROXY_HOPS";
inline constexpr int kDefaultTrustedProxyHops = 1;

// Reads HONUWARE_TRUSTED_PROXY_HOPS. Unset, empty, or anything that
// isn't a whole number of at least 1 gives kDefaultTrustedProxyHops.
int TrustedProxyHops();

// When the proxy is trusted and the request carries X-Forwarded-For,
// returns the entry TrustedProxyHops() from the right: the address our
// own nearest-to-the-internet proxy recorded for the viewer. Entries to
// its left were written by the caller and never count (security review
// tenancy-injection S2 / authentication S4: taking the first entry let
// anyone pick the IP the sign-in limits counted them under). When the
// list is shorter than the hop count, returns its left-most entry.
// When not trusted or the header is missing, returns the empty string;
// an empty chosen entry is returned as the empty string too.
std::string ResolveViewerIp(const crow::request& req);

// Phase 5.5 of the security review: best-effort client-IP resolution
// for the rate-limit / brute-force gate.
//
// Production (CloudFront → EC2): when HONUWARE_TRUST_PROXY is set,
// returns ResolveViewerIp (the real viewer IP CloudFront recorded,
// never an entry the caller wrote). Local dev / test (no proxy): falls back to Crow's
// `req.remote_ip_address` (the connection peer address).
//
// Returns an empty string when neither source has a value — callers
// (the gate, the async recorder) MUST treat this as "couldn't
// determine an IP; skip per-IP logic" rather than as a sentinel.
// The gate's per-IP check explicitly skips on empty input so a
// production deploy with the trust env var off doesn't false-positive.
std::string ResolveClientIp(const crow::request& req);

}  // namespace Auth
