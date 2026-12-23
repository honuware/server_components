#include "stand_in_sign_in.h"

#include <gtest/gtest.h>
#include <gmock/gmock.h>
#include <sodium.h>

#include "business_logic/auth/form_encoding.h"
#include "business_logic/auth/id_token_verifier.h"
#include "business_logic/auth/stand_in_identity_provider.h"
#include "endpoints/endpoint_test_helper.h"
#include "endpoints/web_app.h"
#include "util/json_value.h"

// VAMP Phase 22.7: the stand-in provider's routes.

namespace Endpoints {
namespace {

using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::StartsWith;

crow::response Call(EndpointTestHelper& helper, crow::HTTPMethod method,
                    const std::string& path, const std::string& query = "",
                    const std::string& body = "") {
    crow::request req;
    req.method = method;
    req.url = path;
    if (!query.empty()) req.url_params = crow::query_string(query);
    req.body = body;
    crow::response resp;
    helper.GetWebApp().GetApp().handle_full(req, resp);
    return resp;
}

std::string ChallengeFor(const std::string& verifier) {
    unsigned char digest[crypto_hash_sha256_BYTES];
    crypto_hash_sha256(
        digest, reinterpret_cast<const unsigned char*>(verifier.data()), verifier.size());
    return Auth::Base64UrlEncode(std::string_view(
        reinterpret_cast<const char*>(digest), sizeof(digest)));
}

std::string AuthorizeQuery(const std::string& state = "state-1") {
    return "?client_id=client-1&redirect_uri=https%3A%2F%2Fsignin.example.com%2Freturn&state=" + state +
           "&nonce=nonce-1&code_challenge_method=S256&code_challenge=" + ChallengeFor("the-verifier");
}

const std::string kAuthorizeQuery = AuthorizeQuery();

TEST(StandInSignInEndpointTest, EveryRouteIsANotFoundUntilAStandInIsRegistered) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("StandInUnregistered", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        EXPECT_EQ(Call(helper, crow::HTTPMethod::Get, "/api/stand_in_idp/keys").code, 404);
        EXPECT_EQ(Call(helper, crow::HTTPMethod::Get, "/api/stand_in_idp/google/authorize", kAuthorizeQuery).code, 404);
        EXPECT_EQ(Call(helper, crow::HTTPMethod::Get, "/api/stand_in_idp/google/complete",
                       kAuthorizeQuery + "&email=a%40b.example").code, 404);
        EXPECT_EQ(Call(helper, crow::HTTPMethod::Post, "/api/stand_in_idp/google/token", "", "code=x").code, 404);
    });
}

TEST(StandInSignInEndpointTest, TheKeysAreServed) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("StandInKeys", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        auto standIn = std::make_shared<Auth::StandInIdentityProvider>();
        helper.GetWebApp().SetService<Auth::StandInIdentityProvider>(standIn);

        crow::response resp = Call(helper, crow::HTTPMethod::Get, "/api/stand_in_idp/keys");

        EXPECT_EQ(resp.code, 200);
        EXPECT_THAT(resp.get_header_value("Content-Type"), HasSubstr("json"));
        EXPECT_THAT(resp.body, HasSubstr(standIn->Signer().KeyId()));
    });
}

TEST(StandInSignInEndpointTest, TheSignInPageKeepsTheRequestInHiddenFieldsAndEscapesThem) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("StandInAuthorizePage", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        helper.GetWebApp().SetService<Auth::StandInIdentityProvider>(
            std::make_shared<Auth::StandInIdentityProvider>());

        crow::response resp = Call(helper, crow::HTTPMethod::Get, "/api/stand_in_idp/microsoft/authorize",
                                   AuthorizeQuery("%22%3E%3Cscript%3Ealert(1)%3C%2Fscript%3E"));

        ASSERT_EQ(resp.code, 200);
        EXPECT_THAT(resp.get_header_value("Content-Type"), HasSubstr("text/html"));
        EXPECT_THAT(resp.body, HasSubstr("name=\"client_id\" value=\"client-1\""));
        EXPECT_THAT(resp.body, HasSubstr("action=\"/api/stand_in_idp/microsoft/complete\""));
        EXPECT_THAT(resp.body, Not(HasSubstr("<script>")));
        EXPECT_THAT(resp.body, HasSubstr("&quot;&gt;&lt;script&gt;alert(1)&lt;/script&gt;"));
    });
}

TEST(StandInSignInEndpointTest, ASignInIsASignInPageSubmitThenATokenSwap) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("StandInWholeSignIn", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        auto standIn = std::make_shared<Auth::StandInIdentityProvider>();
        helper.GetWebApp().SetService<Auth::StandInIdentityProvider>(standIn);

        crow::response complete = Call(
            helper, crow::HTTPMethod::Get, "/api/stand_in_idp/google/complete",
            kAuthorizeQuery + "&email=pat%40example.com&first_name=Pat&last_name=Lee&verified=1");
        ASSERT_EQ(complete.code, 302);
        const std::string location = complete.get_header_value("Location");
        ASSERT_THAT(location, StartsWith("https://signin.example.com/return?"));
        auto returned = Auth::ParseFormEncoded(location.substr(location.find('?') + 1));
        EXPECT_EQ(returned.at("state"), "state-1");

        const std::string form = Auth::BuildFormEncoded({
            {"grant_type", "authorization_code"}, {"code", returned.at("code")},
            {"client_id", "client-1"}, {"client_secret", "secret"},
            {"redirect_uri", "https://signin.example.com/return"},
            {"code_verifier", "the-verifier"} });
        crow::response token = Call(helper, crow::HTTPMethod::Post, "/api/stand_in_idp/google/token", "", form);
        ASSERT_EQ(token.code, 200) << token.body;
        EXPECT_THAT(token.body, HasSubstr("id_token"));

        // The same code a second time: gone.
        EXPECT_EQ(Call(helper, crow::HTTPMethod::Post, "/api/stand_in_idp/google/token", "", form).code, 400);
    });
}

TEST(StandInSignInEndpointTest, TheCompletePageNeedsAnEmailAndAWholeRequest) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("StandInCompleteIncomplete", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        helper.GetWebApp().SetService<Auth::StandInIdentityProvider>(
            std::make_shared<Auth::StandInIdentityProvider>());
        EXPECT_EQ(Call(helper, crow::HTTPMethod::Get, "/api/stand_in_idp/google/complete", kAuthorizeQuery).code, 400);
        EXPECT_EQ(Call(helper, crow::HTTPMethod::Get, "/api/stand_in_idp/google/complete",
                       "?email=pat%40example.com").code, 400);
    });
}

TEST(StandInSignInEndpointTest, AnUnknownProviderIsNotFoundEvenWithAStandIn) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("StandInUnknownProvider", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        helper.GetWebApp().SetService<Auth::StandInIdentityProvider>(
            std::make_shared<Auth::StandInIdentityProvider>());
        EXPECT_EQ(Call(helper, crow::HTTPMethod::Get, "/api/stand_in_idp/apple/authorize", kAuthorizeQuery).code, 404);
        EXPECT_EQ(Call(helper, crow::HTTPMethod::Post, "/api/stand_in_idp/apple/token", "", "code=x").code, 404);
    });
}

}  // namespace
}  // namespace Endpoints
