#pragma once

#include <cstdint>
#include <string>

#include <crow.h>

#include "endpoints/endpoint_test_helper.h"
#include "test/src/util/database_test_helper.h"
#include "util/json_value.h"

// What the video endpoint tests share.
namespace VideoTest {

// Server settings for the life of a test.
class ServerConfigScope {
public:
    ServerConfigScope();
    ~ServerConfigScope();
    ServerConfigScope(const ServerConfigScope&) = delete;
    ServerConfigScope& operator=(const ServerConfigScope&) = delete;
};

// Both send the request as whoever is signed in, and wait for queued work.
crow::response Get(EndpointTestHelper& endpointHelper, const std::string& url);
crow::response Post(
    EndpointTestHelper& endpointHelper, const std::string& url, const std::string& body,
    const std::string& ip = "");

// Whether the app's own CSRF guard lets this request through with no token, as
// the server asks it before any handler. (Get and Post go straight to the
// handler: Crow runs the guards only on a real connection.)
bool PassesCsrfGuardWithoutToken(
    EndpointTestHelper& endpointHelper, crow::HTTPMethod method, const std::string& url);

Json::Value Parse(const crow::response& response);

// Signs in somebody new who holds manage_videos, and returns their ID.
int64_t SignInAsManager(
    EndpointTestHelper& endpointHelper, Transaction& transaction, const std::string& email);

// Signs in somebody new with the admin role, and returns their ID.
int64_t SignInAsAdmin(
    EndpointTestHelper& endpointHelper, Transaction& transaction, TestDatabaseUtil& testDb,
    const std::string& email);

void SignOut(EndpointTestHelper& endpointHelper);

// A `ready` video with a YouTube source, straight through the helpers.
int64_t AddPlayableVideo(
    Transaction& transaction, TestDatabaseUtil& testDb, int64_t ownerPersonId,
    const std::string& title, const std::string& visibility = "public",
    const std::string& status = "ready");

}  // namespace VideoTest
