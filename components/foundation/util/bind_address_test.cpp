#include "util/bind_address.h"

#include <cstdlib>
#include <stdexcept>
#include <string>

#include <gtest/gtest.h>

namespace Util {
namespace {

// Cross-platform setenv/unsetenv, as in env_test.cpp. On Windows,
// _putenv_s(name, "") removes the variable, so "set but empty" is the same as
// unset there; both must give the default, so one test covers both platforms.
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

// Restores whatever the test process had (a stream sets 127.0.0.1).
struct BindAddressScope {
    BindAddressScope() {
        const char* value = std::getenv(kBindAddressEnvVar);
        hadValue = value != nullptr;
        if (hadValue) saved = value;
        UnsetEnv(kBindAddressEnvVar);
    }
    ~BindAddressScope() {
        if (hadValue) {
            SetEnv(kBindAddressEnvVar, saved.c_str());
        } else {
            UnsetEnv(kBindAddressEnvVar);
        }
    }
    bool hadValue = false;
    std::string saved;
};

TEST(BindAddressTest, UnsetListensOnEveryAddress) {
    BindAddressScope scope;
    EXPECT_EQ(ReadBindAddress(), "0.0.0.0");
}

TEST(BindAddressTest, SetToLoopbackIsUsed) {
    BindAddressScope scope;
    SetEnv(kBindAddressEnvVar, "127.0.0.1");
    EXPECT_EQ(ReadBindAddress(), "127.0.0.1");
}

TEST(BindAddressTest, SetToAnIpv6AddressIsUsed) {
    BindAddressScope scope;
    SetEnv(kBindAddressEnvVar, "::1");
    EXPECT_EQ(ReadBindAddress(), "::1");
}

TEST(BindAddressTest, SetButEmptyListensOnEveryAddress) {
    BindAddressScope scope;
    SetEnv(kBindAddressEnvVar, "");
    EXPECT_EQ(ReadBindAddress(), "0.0.0.0");
}

TEST(BindAddressTest, HostNameIsRefusedWithTheValueInTheMessage) {
    BindAddressScope scope;
    SetEnv(kBindAddressEnvVar, "localhost");
    try {
        ReadBindAddress();
        FAIL() << "expected a refusal";
    } catch (const std::runtime_error& error) {
        std::string message = error.what();
        EXPECT_NE(message.find("HONUWARE_BIND_ADDRESS"), std::string::npos) << message;
        EXPECT_NE(message.find("'localhost'"), std::string::npos) << message;
    }
}

TEST(BindAddressTest, MalformedAddressesAreRefused) {
    BindAddressScope scope;
    // Windows' own parser takes "1.2.3" and "127.0.0.1:18080"; ours mustn't.
    for (const char* value : {"127.0.0.256", "127.0.0.1:18080", "1.2.3", " 127.0.0.1",
                              "1.2.3.4.5", "1..2.3", "+1.2.3.4", "[::1]:80", "::1%1"}) {
        SetEnv(kBindAddressEnvVar, value);
        EXPECT_THROW(ReadBindAddress(), std::runtime_error) << value;
    }
}

TEST(BindAddressTest, IsIpAddressAcceptsOnlyAddresses) {
    EXPECT_TRUE(IsIpAddress("0.0.0.0"));
    EXPECT_TRUE(IsIpAddress("127.0.0.1"));
    EXPECT_TRUE(IsIpAddress("::"));
    EXPECT_TRUE(IsIpAddress("::1"));
    EXPECT_TRUE(IsIpAddress("255.255.255.255"));
    EXPECT_TRUE(IsIpAddress("::ffff:127.0.0.1"));
    EXPECT_TRUE(IsIpAddress("fe80::1"));
    EXPECT_FALSE(IsIpAddress(""));
    EXPECT_FALSE(IsIpAddress("localhost"));
    EXPECT_FALSE(IsIpAddress("10.0.0"));
}

}  // namespace
}  // namespace Util
