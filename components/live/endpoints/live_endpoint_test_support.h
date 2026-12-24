#pragma once

#include <cstdint>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>

#include <crow.h>

#include "business_logic/live/watch_routes_gate.h"
#include "endpoints/endpoint_test_helper.h"
#include "test/src/util/database_test_helper.h"
#include "util/json_value.h"

// What the live endpoint tests share. The video tests' own support isn't used: an
// app can run these without linking those.
namespace LiveTest {

// Server settings for the life of a test.
class ServerConfigScope {
public:
    ServerConfigScope();
    ~ServerConfigScope();
    ServerConfigScope(const ServerConfigScope&) = delete;
    ServerConfigScope& operator=(const ServerConfigScope&) = delete;
};

// Everything the program logs while this lives.
class LogCapture {
public:
    LogCapture();
    ~LogCapture();
    LogCapture(const LogCapture&) = delete;
    LogCapture& operator=(const LogCapture&) = delete;
    std::string str() const { return buffer_.str(); }

private:
    std::stringstream buffer_;
    std::streambuf* originalOut_;
    std::streambuf* originalErr_;
};

// Both send the request as whoever is signed in, with the guest-view key when there
// is one, and wait for queued work.
crow::response Get(
    EndpointTestHelper& endpointHelper, const std::string& url,
    const std::string& guestViewKey = "", const std::string& ip = "");
crow::response Post(
    EndpointTestHelper& endpointHelper, const std::string& url, const std::string& body,
    const std::string& guestViewKey = "");

// Whether the app's own CSRF guard lets this POST through with no token.
bool PassesCsrfGuardWithoutToken(EndpointTestHelper& endpointHelper, const std::string& url);

Json::Value Parse(const crow::response& response);

// {"<field>": id}, and with more fields when `more` has them (`,"kind":"offer"`).
std::string IdBody(std::string_view field, int64_t id, const std::string& more = "");

// Somebody signed in, to change back to.
struct SignedIn {
    int64_t personId = 0;
    std::string sessionToken;
};

// Each signs in somebody new, whose first name is the email's part before the @. A
// host holds manage_videos.
SignedIn SignInAsMember(
    EndpointTestHelper& endpointHelper, Transaction& transaction, const std::string& email);
SignedIn SignInAsHost(
    EndpointTestHelper& endpointHelper, Transaction& transaction, const std::string& email);

void SignInAgain(EndpointTestHelper& endpointHelper, const SignedIn& person);
void SignOut(EndpointTestHelper& endpointHelper);

// An app's gate that goes by a setting of its own, as a studio's hidden live page
// does: open only while the site's kSetting is "true".
class OpenWhenTheSettingSays : public Live::WatchRoutesGate {
public:
    static constexpr const char* kSetting = "test_show_live_page";
    bool IsOpen(
        Transaction& transaction, DatabaseHelper, Secrets::SecretsHelperPtr secrets) const override {
        return secrets->LookupSecret(transaction, kSetting) == "true";
    }
};

// Registers that gate with the test's app and sets its setting: SetLivePageShown
// again changes it, as a saved setting would, with no restart.
void SetLivePageShown(EndpointTestHelper& endpointHelper, bool shown);

}  // namespace LiveTest
