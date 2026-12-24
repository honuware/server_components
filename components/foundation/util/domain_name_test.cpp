#include "domain_name.h"

#include <string>

#include <gtest/gtest.h>

namespace Util {
namespace {

TEST(DomainNameTest, AcceptsDomainsAsTheyAreStored) {
    for (const char* name : {"studio.example", "www.studio.example", "localhost",
             "acme.localhost", "127.0.0.1", "a", "xn--bcher-kva.example", "1-2.example"}) {
        EXPECT_TRUE(IsDomainName(name)) << name;
    }
    EXPECT_TRUE(IsDomainName(std::string(63, 'a') + ".example"));
}

TEST(DomainNameTest, RefusesAnythingElse) {
    for (const char* name : {"", ".", "Studio.example", "studio.example.", ".studio.example",
             "studio..example", "studio.example:8080", "https://studio.example",
             "studio.example/", "studio example", "-studio.example", "studio-.example",
             "studio_x.example", "studio.example\n", "b\xC3\xBC" "cher.example", "*.example"}) {
        EXPECT_FALSE(IsDomainName(name)) << name;
    }
    EXPECT_FALSE(IsDomainName(std::string(64, 'a') + ".example"));
    std::string tooLong = "a";
    while (tooLong.size() <= 253) tooLong += ".a";
    EXPECT_FALSE(IsDomainName(tooLong));
}

TEST(DomainNameTest, ReadsTheDomainFromAHostHeader) {
    EXPECT_EQ(DomainFromHostHeader("studio.example"), "studio.example");
    EXPECT_EQ(DomainFromHostHeader("STUDIO.Example"), "studio.example");
    EXPECT_EQ(DomainFromHostHeader("studio.example:8443"), "studio.example");
    EXPECT_EQ(DomainFromHostHeader("studio.example."), "studio.example");
    EXPECT_EQ(DomainFromHostHeader("Studio.example.:443"), "studio.example");
}

TEST(DomainNameTest, AHostHeaderThatIsNotADomainNamesNone) {
    for (const char* host : {"", ":80", ".", "[::1]:80", "studio.example:", "studio.example:80:80",
             "studio.example:80x", "studio.example:123456", "studio.example..", " studio.example",
             "studio.example, other.example", "studio.example/path", "user@studio.example"}) {
        EXPECT_FALSE(DomainFromHostHeader(host).has_value()) << host;
    }
}

}  // namespace
}  // namespace Util
