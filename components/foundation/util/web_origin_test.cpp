#include "util/web_origin.h"

#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace Util {
namespace {

using Cases = std::vector<std::pair<std::string, std::string>>;

// What was typed, and the origin it becomes.
Cases AcceptedCases() {
    std::string longestLabel(63, 'a');
    // Three 63-character labels, their dots, and 61 more characters: 253.
    std::string longestHost = longestLabel + "." + longestLabel + "." + longestLabel + "." + std::string(61, 'b');
    return {
        {"https://partner.example", "https://partner.example"},
        {"partner.example", "https://partner.example"},
        {"www.partner.example", "https://www.partner.example"},
        {" \tpartner.example\t ", "https://partner.example"},
        {"HTTPS://Partner.EXAMPLE", "https://partner.example"},
        {"https://partner.example/", "https://partner.example"},
        {"https://partner.example/schedule", "https://partner.example"},
        {"https://partner.example/@studio", "https://partner.example"},
        {"partner.example/our-classes?day=1#top", "https://partner.example"},
        {"https://partner.example?day=1", "https://partner.example"},
        {"partner.example?from=http://other.example", "https://partner.example"},
        {"https://partner.example#top", "https://partner.example"},
        {"https://partner.example:8443", "https://partner.example:8443"},
        {"partner.example:8443/schedule", "https://partner.example:8443"},
        {"https://partner.example:1", "https://partner.example:1"},
        {"https://partner.example:65535", "https://partner.example:65535"},
        {"https://partner.example:08443", "https://partner.example:8443"},
        {"https://partner.example:443", "https://partner.example"},
        {"https://partner.example.", "https://partner.example"},
        {"https://partner.example.:8443", "https://partner.example:8443"},
        {"https://my-studio2.example", "https://my-studio2.example"},
        {"https://3.partner.example", "https://3.partner.example"},
        {"https://xn--caf-dma.example", "https://xn--caf-dma.example"},
        {"https://" + longestLabel + ".example", "https://" + longestLabel + ".example"},
        {"https://" + longestHost, "https://" + longestHost},
    };
}

void ExpectRefused(const std::vector<std::string>& typed, const std::string& problem) {
    for (const std::string& address : typed) {
        NormalizedOrigin result = NormalizeHttpsOrigin(address);
        EXPECT_EQ(result.origin, "") << address;
        EXPECT_EQ(result.problem, problem) << address;
    }
}

TEST(WebOriginTest, AcceptedAddressesBecomeTheirOrigin) {
    for (const auto& [typed, origin] : AcceptedCases()) {
        NormalizedOrigin result = NormalizeHttpsOrigin(typed);
        EXPECT_EQ(result.origin, origin) << typed;
        EXPECT_EQ(result.problem, "") << typed;
    }
}

TEST(WebOriginTest, AnAcceptedOriginComesBackUnchanged) {
    for (const auto& [typed, origin] : AcceptedCases()) {
        std::string once = NormalizeHttpsOrigin(typed).origin;
        NormalizedOrigin twice = NormalizeHttpsOrigin(once);
        EXPECT_EQ(twice.origin, once) << typed;
        EXPECT_EQ(twice.problem, "") << typed;
    }
}

TEST(WebOriginTest, OnlyHttpsIsAccepted) {
    ExpectRefused({"http://a.example", "HTTP://a.example", "ftp://a.example", "://a.example",
                   "javascript://a.example"},
        "must start with https://");
}

TEST(WebOriginTest, AWildcardIsRefused) {
    ExpectRefused({"https://*.wixsite.com", "*.wixsite.com", "*", "https://*",
                   "https://x.example; script-src *"},
        "can't use a wildcard");
}

TEST(WebOriginTest, AUserNameIsRefused) {
    ExpectRefused({"https://user@a.example", "https://user:secret@a.example", "user@a.example"},
        "can't include a user name");
}

TEST(WebOriginTest, AnIpAddressIsRefused) {
    ExpectRefused({"https://10.0.0.1", "10.0.0.1", "https://10.0.0.1:8443", "https://10.0.0.1.",
                   "https://10.0.0.0x1", "https://a.example.0x", "https://[::1]", "https://[::1]:8443"},
        "must be a name, not an IP address");
}

TEST(WebOriginTest, AnythingElseIsNotAWebsiteAddress) {
    std::string longLabel(64, 'a');
    std::string label(63, 'a');
    std::string longHost = label + "." + label + "." + label + "." + std::string(62, 'b');
    ASSERT_EQ(longHost.size(), 254u);
    ExpectRefused({
        "", "  \t ", "https:", "https://", "https:///schedule", "data:", "javascript:alert(1)",
        "'self'", "'unsafe-inline'", "\"a.example\"",
        "https://localhost", "localhost", "localhost:4200",
        "https://a..example", "https://.a.example", "https://a.example..", "https://.",
        "https://-a.example", "https://a-.example", "https://a.-example", "https://a.example-",
        "https://a b.example", "https://a.example b.example", "https://a\t.example",
        "https://a.example;", "https://a.example; script-src 'self'", "https://a.example,b.example",
        "https://a.example\r\nSet-Cookie: x=1", "https://a.example\r\n", "https://a.example\n",
        std::string("https://a\0.example", 18),
        "https://a.example\\path", "https://a_b.example", "https://a%2e.example",
        "https://caf\xC3\xA9.example",
        "https://" + longLabel + ".example", "https://" + longHost,
        "https://a.example:", "https://a.example:0", "https://a.example:65536",
        "https://a.example:99999999999999999999", "https://a.example:-1", "https://a.example:80a",
        "https://a.example:80:80",
    }, "isn't a website address");
}

}  // namespace
}  // namespace Util
