#include "proxy_trust.h"

#include <cstdlib>
#include <string>

#include <crow.h>
#include <gtest/gtest.h>

namespace Auth {
namespace {

// --- Helpers ---

void SetEnv(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, /*overwrite=*/1);
#endif
}

void UnsetEnv(const char* name) {
#ifdef _WIN32
    _putenv_s(name, "");
#else
    unsetenv(name);
#endif
}

// RAII guard that scrubs BOTH the canonical HONUWARE_TRUST_PROXY and the
// legacy KNOTTYYOGA_TRUST_PROXY on entry and exit so a leaked env var from
// one test — or from the developer's launch environment via the fallback —
// cannot influence the next (Phase 1.1 env-var rename).
class ProxyTrustEnvScope {
public:
    ProxyTrustEnvScope() {
        UnsetEnv("HONUWARE_TRUST_PROXY");
        UnsetEnv("KNOTTYYOGA_TRUST_PROXY");
        UnsetEnv(kTrustedProxyHopsEnvVar);
    }
    ~ProxyTrustEnvScope() {
        UnsetEnv("HONUWARE_TRUST_PROXY");
        UnsetEnv("KNOTTYYOGA_TRUST_PROXY");
        UnsetEnv(kTrustedProxyHopsEnvVar);
    }
};

crow::request MakeReq() {
    return crow::request{};
}

void AddHeader(crow::request& req, std::string_view name, std::string_view value) {
    req.add_header(std::string(name), std::string(value));
}

// --- ProxyTrustEnabled ---

TEST(ProxyTrustEnabledTest, DefaultsToFalseWhenUnset) {
    ProxyTrustEnvScope scope;
    EXPECT_FALSE(ProxyTrustEnabled());
}

TEST(ProxyTrustEnabledTest, EmptyValueIsFalse) {
    ProxyTrustEnvScope scope;
    SetEnv("KNOTTYYOGA_TRUST_PROXY", "");
    EXPECT_FALSE(ProxyTrustEnabled());
}

TEST(ProxyTrustEnabledTest, OneIsTrue) {
    ProxyTrustEnvScope scope;
    SetEnv("KNOTTYYOGA_TRUST_PROXY", "1");
    EXPECT_TRUE(ProxyTrustEnabled());
}

// Phase 1.1 rename: the canonical HONUWARE_TRUST_PROXY name works on its own.
TEST(ProxyTrustEnabledTest, HonuwareNameIsTrue) {
    ProxyTrustEnvScope scope;
    SetEnv("HONUWARE_TRUST_PROXY", "1");
    EXPECT_TRUE(ProxyTrustEnabled());
}

// The canonical name takes precedence over the legacy one: HONUWARE="0"
// (even set-empty-to-non-empty "0") wins over KNOTTYYOGA="1".
TEST(ProxyTrustEnabledTest, HonuwareNameWinsOverLegacy) {
    ProxyTrustEnvScope scope;
    SetEnv("HONUWARE_TRUST_PROXY", "0");
    SetEnv("KNOTTYYOGA_TRUST_PROXY", "1");
    EXPECT_FALSE(ProxyTrustEnabled());
}

// When the canonical name is unset, the legacy name still works (fallback).
TEST(ProxyTrustEnabledTest, LegacyNameUsedWhenHonuwareUnset) {
    ProxyTrustEnvScope scope;
    SetEnv("KNOTTYYOGA_TRUST_PROXY", "true");
    EXPECT_TRUE(ProxyTrustEnabled());
}

TEST(ProxyTrustEnabledTest, TrueLowercaseIsTrue) {
    ProxyTrustEnvScope scope;
    SetEnv("KNOTTYYOGA_TRUST_PROXY", "true");
    EXPECT_TRUE(ProxyTrustEnabled());
}

TEST(ProxyTrustEnabledTest, TrueMixedCaseIsTrue) {
    ProxyTrustEnvScope scope;
    SetEnv("KNOTTYYOGA_TRUST_PROXY", "True");
    EXPECT_TRUE(ProxyTrustEnabled());
}

TEST(ProxyTrustEnabledTest, ZeroIsFalse) {
    ProxyTrustEnvScope scope;
    SetEnv("KNOTTYYOGA_TRUST_PROXY", "0");
    EXPECT_FALSE(ProxyTrustEnabled());
}

TEST(ProxyTrustEnabledTest, FalseIsFalse) {
    ProxyTrustEnvScope scope;
    SetEnv("KNOTTYYOGA_TRUST_PROXY", "false");
    EXPECT_FALSE(ProxyTrustEnabled());
}

TEST(ProxyTrustEnabledTest, GarbageValueIsFalse) {
    ProxyTrustEnvScope scope;
    SetEnv("KNOTTYYOGA_TRUST_PROXY", "yes-please");
    EXPECT_FALSE(ProxyTrustEnabled());
}

// --- TrustedProxyHops ---

TEST(TrustedProxyHopsTest, DefaultsToOneWhenUnset) {
    ProxyTrustEnvScope scope;
    EXPECT_EQ(TrustedProxyHops(), 1);
}

TEST(TrustedProxyHopsTest, ReadsAPositiveWholeNumber) {
    ProxyTrustEnvScope scope;
    SetEnv(kTrustedProxyHopsEnvVar, "2");
    EXPECT_EQ(TrustedProxyHops(), 2);
}

TEST(TrustedProxyHopsTest, TrimsWhitespace) {
    ProxyTrustEnvScope scope;
    SetEnv(kTrustedProxyHopsEnvVar, " 3 ");
    EXPECT_EQ(TrustedProxyHops(), 3);
}

// Zero would mean "trust no proxy" while trust-proxy is on; anything that
// isn't a whole number of at least one falls back to the default.
TEST(TrustedProxyHopsTest, InvalidValuesFallBackToOne) {
    ProxyTrustEnvScope scope;
    for (const char* value : {"0", "-1", "two", "2x", "1.5"}) {
        SetEnv(kTrustedProxyHopsEnvVar, value);
        EXPECT_EQ(TrustedProxyHops(), 1) << "value: " << value;
    }
}

// --- ResolveViewerScheme ---

TEST(ResolveViewerSchemeTest, ReturnsEmptyWhenProxyNotTrusted) {
    ProxyTrustEnvScope scope;  // KNOTTYYOGA_TRUST_PROXY unset
    auto req = MakeReq();
    AddHeader(req, "X-Forwarded-Proto", "https");
    EXPECT_EQ(ResolveViewerScheme(req), "");
}

TEST(ResolveViewerSchemeTest, ReturnsHeaderWhenTrusted) {
    ProxyTrustEnvScope scope;
    SetEnv("KNOTTYYOGA_TRUST_PROXY", "1");
    auto req = MakeReq();
    AddHeader(req, "X-Forwarded-Proto", "https");
    EXPECT_EQ(ResolveViewerScheme(req), "https");
}

TEST(ResolveViewerSchemeTest, ReturnsHttpWhenTrustedAndHeaderIsHttp) {
    ProxyTrustEnvScope scope;
    SetEnv("KNOTTYYOGA_TRUST_PROXY", "1");
    auto req = MakeReq();
    AddHeader(req, "X-Forwarded-Proto", "http");
    EXPECT_EQ(ResolveViewerScheme(req), "http");
}

TEST(ResolveViewerSchemeTest, ReturnsEmptyWhenTrustedButHeaderMissing) {
    ProxyTrustEnvScope scope;
    SetEnv("KNOTTYYOGA_TRUST_PROXY", "1");
    auto req = MakeReq();
    EXPECT_EQ(ResolveViewerScheme(req), "");
}

TEST(ResolveViewerSchemeTest, TrimsLeadingAndTrailingWhitespace) {
    ProxyTrustEnvScope scope;
    SetEnv("KNOTTYYOGA_TRUST_PROXY", "1");
    auto req = MakeReq();
    AddHeader(req, "X-Forwarded-Proto", "  https  ");
    EXPECT_EQ(ResolveViewerScheme(req), "https");
}

// --- ResolveViewerIp ---

TEST(ResolveViewerIpTest, ReturnsEmptyWhenProxyNotTrusted) {
    ProxyTrustEnvScope scope;
    auto req = MakeReq();
    AddHeader(req, "X-Forwarded-For", "203.0.113.7");
    EXPECT_EQ(ResolveViewerIp(req), "");
}

TEST(ResolveViewerIpTest, ReturnsSingleIpWhenTrusted) {
    ProxyTrustEnvScope scope;
    SetEnv("KNOTTYYOGA_TRUST_PROXY", "1");
    auto req = MakeReq();
    AddHeader(req, "X-Forwarded-For", "203.0.113.7");
    EXPECT_EQ(ResolveViewerIp(req), "203.0.113.7");
}

TEST(ResolveViewerIpTest, ReturnsRightMostIpFromCommaSeparatedList) {
    // CloudFront APPENDS the viewer's address to whatever X-Forwarded-For
    // the viewer sent, so with one trusted hop the right-most entry is
    // the real viewer and everything before it is the caller's own
    // writing (security review tenancy-injection S2 / authentication S4).
    ProxyTrustEnvScope scope;
    SetEnv("KNOTTYYOGA_TRUST_PROXY", "1");
    auto req = MakeReq();
    AddHeader(req, "X-Forwarded-For",
        "203.0.113.7, 198.51.100.42, 192.0.2.1");
    EXPECT_EQ(ResolveViewerIp(req), "192.0.2.1");
}

// The plan's case: a made-up first entry never becomes the viewer's IP.
TEST(ResolveViewerIpTest, IgnoresAnEntryTheCallerWrote) {
    ProxyTrustEnvScope scope;
    SetEnv("HONUWARE_TRUST_PROXY", "1");
    auto req = MakeReq();
    AddHeader(req, "X-Forwarded-For", "1.2.3.4, 203.0.113.7");
    EXPECT_EQ(ResolveViewerIp(req), "203.0.113.7");
}

// Two trusted hops (CloudFront, then a load balancer): the viewer is the
// second entry from the right; the right-most is CloudFront's own address
// as the load balancer saw it.
TEST(ResolveViewerIpTest, TwoTrustedHopsTakesSecondFromTheRight) {
    ProxyTrustEnvScope scope;
    SetEnv("HONUWARE_TRUST_PROXY", "1");
    SetEnv(kTrustedProxyHopsEnvVar, "2");
    auto req = MakeReq();
    AddHeader(req, "X-Forwarded-For", "1.2.3.4, 203.0.113.7, 130.176.0.9");
    EXPECT_EQ(ResolveViewerIp(req), "203.0.113.7");
}

// A list shorter than the hop count was written entirely by our own
// proxies, so its left-most entry is the farthest one's view.
TEST(ResolveViewerIpTest, ShorterListThanTheHopsTakesTheLeftMost) {
    ProxyTrustEnvScope scope;
    SetEnv("HONUWARE_TRUST_PROXY", "1");
    SetEnv(kTrustedProxyHopsEnvVar, "3");
    auto req = MakeReq();
    AddHeader(req, "X-Forwarded-For", "203.0.113.7, 130.176.0.9");
    EXPECT_EQ(ResolveViewerIp(req), "203.0.113.7");
}

// Commas the caller adds (empty entries) shift nothing on the right.
TEST(ResolveViewerIpTest, EmptyEntriesTheCallerWroteDoNotCount) {
    ProxyTrustEnvScope scope;
    SetEnv("HONUWARE_TRUST_PROXY", "1");
    auto req = MakeReq();
    AddHeader(req, "X-Forwarded-For", ",, 1.2.3.4,,203.0.113.7");
    EXPECT_EQ(ResolveViewerIp(req), "203.0.113.7");
}

TEST(ResolveViewerIpTest, TrimsWhitespaceAroundTheRightMostIp) {
    ProxyTrustEnvScope scope;
    SetEnv("HONUWARE_TRUST_PROXY", "1");
    auto req = MakeReq();
    AddHeader(req, "X-Forwarded-For", "1.2.3.4 ,   203.0.113.7  ");
    EXPECT_EQ(ResolveViewerIp(req), "203.0.113.7");
}

// An empty right-most entry is "no address": ResolveClientIp then falls
// back to the connection peer rather than to a caller-written entry.
TEST(ResolveViewerIpTest, EmptyRightMostEntryGivesEmpty) {
    ProxyTrustEnvScope scope;
    SetEnv("HONUWARE_TRUST_PROXY", "1");
    auto req = MakeReq();
    AddHeader(req, "X-Forwarded-For", "1.2.3.4, ");
    EXPECT_EQ(ResolveViewerIp(req), "");
}

TEST(ResolveViewerIpTest, TrimsWhitespaceAroundFirstIp) {
    ProxyTrustEnvScope scope;
    SetEnv("KNOTTYYOGA_TRUST_PROXY", "1");
    auto req = MakeReq();
    AddHeader(req, "X-Forwarded-For", "  203.0.113.7  ");
    EXPECT_EQ(ResolveViewerIp(req), "203.0.113.7");
}

TEST(ResolveViewerIpTest, ReturnsEmptyWhenTrustedButHeaderMissing) {
    ProxyTrustEnvScope scope;
    SetEnv("KNOTTYYOGA_TRUST_PROXY", "1");
    auto req = MakeReq();
    EXPECT_EQ(ResolveViewerIp(req), "");
}

TEST(ResolveViewerIpTest, ReturnsEmptyWhenTrustedAndHeaderEmpty) {
    ProxyTrustEnvScope scope;
    SetEnv("KNOTTYYOGA_TRUST_PROXY", "1");
    auto req = MakeReq();
    AddHeader(req, "X-Forwarded-For", "");
    EXPECT_EQ(ResolveViewerIp(req), "");
}

// --- ResolveClientIp (Phase 5.5 of the security review) ---

// When the proxy is trusted and the header is set, ResolveClientIp
// matches ResolveViewerIp.
TEST(ResolveClientIpTest, PrefersForwardedHeaderWhenProxyTrusted) {
    ProxyTrustEnvScope scope;
    SetEnv("KNOTTYYOGA_TRUST_PROXY", "1");
    auto req = MakeReq();
    AddHeader(req, "X-Forwarded-For", "203.0.113.7, 198.51.100.42");
    req.remote_ip_address = "172.16.0.5";  // CloudFront edge — should be ignored
    EXPECT_EQ(ResolveClientIp(req), "198.51.100.42");
}

// The plan's case through ResolveClientIp, which every sign-in endpoint
// and the waiver code call: the caller's made-up first entry is ignored.
TEST(ResolveClientIpTest, IgnoresAnEntryTheCallerWrote) {
    ProxyTrustEnvScope scope;
    SetEnv("HONUWARE_TRUST_PROXY", "1");
    auto req = MakeReq();
    AddHeader(req, "X-Forwarded-For", "1.2.3.4, 203.0.113.7");
    req.remote_ip_address = "172.16.0.5";
    EXPECT_EQ(ResolveClientIp(req), "203.0.113.7");
}

// Without a trusted proxy, the connection peer address is the only
// signal we have. Tests that synthesize a request without a peer get
// the empty string — the gate treats that as "skip per-IP path".
TEST(ResolveClientIpTest, FallsBackToConnectionPeerWhenProxyUntrusted) {
    ProxyTrustEnvScope scope;  // env var unset
    auto req = MakeReq();
    AddHeader(req, "X-Forwarded-For", "203.0.113.7");  // ignored without trust
    req.remote_ip_address = "127.0.0.1";
    EXPECT_EQ(ResolveClientIp(req), "127.0.0.1");
}

// Proxy is trusted but the header is missing — the connection peer
// is still the right fallback (the request didn't actually transit
// through the trusted proxy).
TEST(ResolveClientIpTest, FallsBackToConnectionPeerWhenForwardedHeaderMissing) {
    ProxyTrustEnvScope scope;
    SetEnv("KNOTTYYOGA_TRUST_PROXY", "1");
    auto req = MakeReq();
    req.remote_ip_address = "10.0.0.1";
    EXPECT_EQ(ResolveClientIp(req), "10.0.0.1");
}

// Neither source has a value — return empty so the gate's per-IP
// check skips. Locks the "no IP available" contract.
TEST(ResolveClientIpTest, ReturnsEmptyWhenNeitherSourceAvailable) {
    ProxyTrustEnvScope scope;  // env var unset
    auto req = MakeReq();
    EXPECT_EQ(ResolveClientIp(req), "");
}

}  // namespace
}  // namespace Auth
