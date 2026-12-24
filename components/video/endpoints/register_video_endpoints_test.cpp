#include "endpoints/register_video_endpoints.h"

#include <string>

#include <gtest/gtest.h>

#include "business_logic/auth/server_config.h"
#include "endpoints/endpoint_test_helper.h"
#include "endpoints/security_headers.h"
#include "test/src/util/database_test_helper.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"

namespace Endpoints {
namespace {

// test/main.cpp and an app's test main register the video routes before any WebApp
// is made, as the app itself does. The policy a page is sent with in production
// then lets a video file on another site play, with nothing more asked of the app.
TEST(RegisterVideoEndpointsTest, PagesMayPlayAVideoFileFromAnotherSite) {
    RegisterVideoEndpoints();
    Auth::ServerConfig::Shutdown();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VideoFilePolicy", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        auto secrets = endpointHelper.GetSecretsHelper();
        secrets->AddSecret(transaction, Secrets::kServerProductionMode, "true");
        secrets->AddSecret(transaction, Secrets::kWebsiteAddress, "studio.example");
        Auth::ServerConfig::Initialize(transaction, secrets, &endpointHelper.GetWebApp());

        auto& headers = endpointHelper.GetWebApp().GetApp().get_middleware<SecurityHeaders>();
        headers.SetEnabled(true);
        for (const std::string address : { "/", "/videos/7" }) {
            crow::request request;
            request.url = address;
            crow::response response;
            SecurityHeaders::context context;
            headers.after_handle(request, response, context);
            const std::string policy = response.get_header_value("Content-Security-Policy");
            EXPECT_NE(policy.find("; media-src 'self' https:; "), std::string::npos)
                << address << ": " << policy;
            // Only files that are played: scripts are still our own alone.
            EXPECT_NE(policy.find("script-src 'self';"), std::string::npos) << policy;
        }
    });
    Auth::ServerConfig::Shutdown();
}

}  // namespace
}  // namespace Endpoints
