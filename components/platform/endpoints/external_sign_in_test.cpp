#include "external_sign_in.h"

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include "business_logic/auth/cookie_manager_test_util.h"
#include "business_logic/auth/external_login_linker.h"
#include "business_logic/auth/external_sign_in_helper.h"
#include "business_logic/auth/form_encoding.h"
#include "business_logic/auth/person.h"
#include "business_logic/auth/server_config.h"
#include "business_logic/auth/stand_in_identity_provider.h"
#include "business_logic/tenancy/tenant_header.h"
#include "db_schema/auth_events.h"
#include "endpoints/endpoint_test_helper.h"
#include "endpoints/registration_hooks.h"
#include "endpoints/web_app.h"
#include "sql_util/table_helpers/external_login_codes.h"
#include "sql_util/table_helpers/people.h"
#include "sql_util/table_helpers/person_external_logins.h"
#include "util/http/http_client_test_util.h"
#include "util/json_value.h"
#include "util/mail/mail_helper_test_util.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"
#include "util/thread_pool.h"

// VAMP Phase 22.5. Endpoint tests flush the ThreadPool after every call: the
// finish endpoint queues a login_attempts insert that runs on the test's own
// connection.

namespace Endpoints {
namespace {

using ::testing::HasSubstr;
using ::testing::StartsWith;

constexpr const char* kAddress = "https://signin.example.com";
constexpr const char* kStudioBase = "https://studio.example.com";
constexpr const char* kPlatformSite = "platform-site";
constexpr const char* kStudioSite = "studio-site";

struct Fixture {
    TestDatabaseUtil& testDb;
    Transaction& transaction;
    EndpointTestHelper helper;
    std::shared_ptr<Auth::StandInIdentityProvider> standIn =
        std::make_shared<Auth::StandInIdentityProvider>();
    Http::Test::TestHttpClientPtr http = Http::Test::MakeTestHttpClient();

    Fixture(TestDatabaseUtil& db, Transaction& txn)
        : testDb(db), transaction(txn), helper(txn, db) {
        http->SetResponseHandler([this](const Http::HttpRequest& request) {
            return standIn->Handle(request);
        });
        helper.GetWebApp().SetService<Auth::StandInIdentityProvider>(standIn);
        helper.GetWebApp().SetService<Auth::ExternalSignInHelper>(
            std::make_shared<Auth::ExternalSignInHelper>(http, standIn));
        auto secrets = helper.GetSecretsHelper();
        secrets->AddSecret(txn, Secrets::kExternalSignIn, "both");
        secrets->AddSecret(txn, Secrets::kExternalSignInAddress, kAddress);
        secrets->AddSecret(txn, Secrets::kExternalSignInGoogleClientId, "google-client");
        secrets->AddSecret(txn, Secrets::kExternalSignInGoogleClientSecret, "google-secret");
        secrets->AddSecret(txn, Secrets::kExternalSignInMicrosoftClientId, "microsoft-client");
        secrets->AddSecret(txn, Secrets::kExternalSignInMicrosoftClientSecret, "microsoft-secret");
        secrets->AddSecret(txn, Secrets::kWebsiteAddressLogin, kStudioBase);
    }

    // Two sites over the one test database: the shared address and a studio.
    void UseTwoSites() {
        helper.InstallControlModeTenants(transaction, kPlatformSite, kStudioSite);
    }

    crow::response Send(
        crow::HTTPMethod method, const std::string& path, const std::string& query = "",
        const std::string& body = "", const std::string& site = "",
        const std::string& ip = "198.51.100.7") {
        crow::request req;
        req.method = method;
        req.url = path;
        if (!query.empty()) req.url_params = crow::query_string(query);
        req.body = body;
        req.remote_ip_address = ip;
        req.add_header("User-Agent", "UnitTestUA/22");
        if (!site.empty()) req.add_header(std::string(Tenancy::kSiteHeaderName), site);
        crow::response resp;
        helper.GetWebApp().GetApp().handle_full(req, resp);
        ThreadPool::GetInstance().Shutdown();
        return resp;
    }

    crow::response Finish(const Json::JsonObject& body, const std::string& site = "",
                          const std::string& ip = "198.51.100.7") {
        return Send(crow::HTTPMethod::Post, "/api/external_sign_in/finish", "",
                    Json::Value(body).ToString(), site, ip);
    }

    // A one-time code in the default (fixed) site's database.
    std::string AddCode(const std::string& provider, const std::string& subject,
                        const std::string& email, bool verified,
                        const std::string& site = std::string(EndpointTestHelper::kDefaultTestSiteKey)) {
        static int counter = 0;
        const std::string code = "endpoint-code-" + std::to_string(++counter);
        TableHelpers::ExternalLoginCodeIdentity identity;
        identity.provider = provider;
        identity.subject = subject;
        identity.email = email;
        identity.emailVerified = verified;
        identity.firstName = "Pat";
        identity.lastName = "Lee";
        TableHelpers::ExternalLoginCodes codes(testDb.GetDatabaseHelper());
        const int64_t now = std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT now_us()"));
        codes.AddCode(transaction, Auth::HashExternalLoginCode(code), identity, site,
                      now + 5LL * 60LL * 1000000LL);
        return code;
    }

    int64_t EventCount(std::string_view kind) {
        return std::stoll(transaction.RunSqlStatementReturningOneValue(
            "SELECT count(*) FROM auth_events WHERE kind = $1", std::string(kind)));
    }

    bool SignedIn() {
        auto& cookies = helper.GetCookieManagerTest()->GetCookies();
        auto found = cookies.find("session_token");
        return found != cookies.end() && !found->second.empty();
    }

    int64_t AddPerson(const std::string& email, const std::string& password = "right-password") {
        Auth::PersonHelper(testDb.GetDatabaseHelper()).CreateFullyValidatedUser(
            transaction, Auth::PersonInfo{ email, "Alice", "Smith" }, password,
            helper.GetSecretsHelper());
        return std::stoll(TableHelpers::People(testDb.GetDatabaseHelper())
                              .LookupPersonByEmail(transaction, email).at("id"));
    }
};

template <typename Body>
void WithFixture(const char* name, Body body) {
    // The cookies the endpoints set read the server's mode.
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction(name, [&](Transaction& transaction) {
        Fixture fixture(testDb, transaction);
        body(fixture);
    });
    Auth::ServerConfig::Shutdown();
}

Json::Value BodyOf(const crow::response& resp) { return Json::Value::FromText(resp.body); }

std::string StringIn(const Json::Value& value, const char* name) {
    const Json::Value* child = nullptr;
    return value.HasChild(name, &child) && child->Is<std::string>() ? child->Get<std::string>() : "";
}

Json::JsonObject Body(std::initializer_list<std::pair<const std::string, Json::Value>> fields) {
    return Json::JsonObject(fields);
}

// ---- the whole walk across two sites --------------------------------------

TEST(ExternalSignInEndpointTest, SigningUpWithGoogleThenSigningInAgainAcrossTheSharedAddress) {
    WithFixture("ExternalWholeWalk", [](Fixture& f) {
        f.UseTwoSites();
        auto cookieJar = f.helper.GetCookieManagerTest();

        // 1. The studio's page sends the person to the shared address.
        crow::response start = f.Send(
            crow::HTTPMethod::Get, "/api/external_sign_in/start",
            std::string("?provider=google&site=") + kStudioSite, "", kPlatformSite);
        ASSERT_EQ(start.code, 302);
        const std::string toProvider = start.get_header_value("Location");
        EXPECT_THAT(toProvider, StartsWith(std::string(kAddress) + "/api/stand_in_idp/google/authorize?"));
        ASSERT_FALSE(cookieJar->GetCookies().at("external_sign_in_state").empty());
        const auto& props = cookieJar->GetCookieProperties().at("external_sign_in_state");
        EXPECT_TRUE(props.httpOnly);
        EXPECT_EQ(props.sameSite, Auth::CookieSameSitePolicy::Lax);
        EXPECT_EQ(props.path, "/api/external_sign_in");

        // 2. The person signs in at (the stand-in) Google.
        const auto query = Auth::ParseFormEncoded(toProvider.substr(toProvider.find('?') + 1));
        Auth::StandInIdentity identity;
        identity.email = "pat@example.com";
        identity.subject = "google-pat";
        identity.firstName = "Pat";
        identity.lastName = "Lee";
        const std::string back = f.standIn->Complete("google", query, identity);
        const auto returned = Auth::ParseFormEncoded(back.substr(back.find('?') + 1));

        // 3. Google sends them back to the shared address; they go on to the studio.
        crow::response ret = f.Send(
            crow::HTTPMethod::Get, "/api/external_sign_in/return",
            "?code=" + returned.at("code") + "&state=" + returned.at("state"), "", kPlatformSite);
        ASSERT_EQ(ret.code, 302);
        const std::string toStudio = ret.get_header_value("Location");
        EXPECT_THAT(toStudio, StartsWith(std::string(kStudioBase) + "/external-sign-in?code="));
        EXPECT_THAT(ret.get_header_value("Cache-Control"), HasSubstr("no-store"));
        EXPECT_TRUE(cookieJar->GetCookies().at("external_sign_in_state").empty()) << "the cookie is spent";
        const std::string code = Auth::ParseFormEncoded(toStudio.substr(toStudio.find('?') + 1)).at("code");

        // 4. The studio's page swaps the code. A new account needs its name.
        crow::response nameStep = f.Finish(Body({ {"code", Json::Value(code)} }), kStudioSite);
        ASSERT_EQ(nameStep.code, 200) << nameStep.body;
        EXPECT_EQ(StringIn(BodyOf(nameStep), "status"), "name_required");
        EXPECT_EQ(StringIn(BodyOf(nameStep), "first_name"), "Pat");
        EXPECT_FALSE(f.SignedIn());

        crow::response signedUp = f.Finish(Body({
            {"code", Json::Value(code)},
            {"first_name", Json::Value("Pat")},
            {"last_name", Json::Value("Lee")} }), kStudioSite);
        ASSERT_EQ(signedUp.code, 200) << signedUp.body;
        EXPECT_EQ(StringIn(BodyOf(signedUp), "status"), "signed_in");
        EXPECT_TRUE(BodyOf(signedUp).Get<Json::JsonObject>().at("new_account").Get<bool>());
        EXPECT_TRUE(f.SignedIn());
        EXPECT_EQ(f.EventCount(DbSchema::kAuthEventsKindLoginSuccess), 1);
        EXPECT_EQ(f.EventCount(DbSchema::kAuthEventsKindExternalLoginLinked), 1);

        // The code was used up.
        EXPECT_EQ(f.Finish(Body({ {"code", Json::Value(code)} }), kStudioSite).code, 400);

        // 5. Sign out (the jar), and sign in again: the link finds the account.
        cookieJar->ClearCookies();
        EXPECT_FALSE(f.SignedIn());
        crow::response start2 = f.Send(
            crow::HTTPMethod::Get, "/api/external_sign_in/start",
            std::string("?provider=google&site=") + kStudioSite, "", kPlatformSite);
        ASSERT_EQ(start2.code, 302);
        const std::string toProvider2 = start2.get_header_value("Location");
        const std::string back2 = f.standIn->Complete(
            "google", Auth::ParseFormEncoded(toProvider2.substr(toProvider2.find('?') + 1)), identity);
        const auto returned2 = Auth::ParseFormEncoded(back2.substr(back2.find('?') + 1));
        crow::response ret2 = f.Send(
            crow::HTTPMethod::Get, "/api/external_sign_in/return",
            "?code=" + returned2.at("code") + "&state=" + returned2.at("state"), "", kPlatformSite);
        ASSERT_EQ(ret2.code, 302);
        const std::string toStudio2 = ret2.get_header_value("Location");
        const std::string code2 = Auth::ParseFormEncoded(toStudio2.substr(toStudio2.find('?') + 1)).at("code");
        crow::response again = f.Finish(Body({ {"code", Json::Value(code2)} }), kStudioSite);
        ASSERT_EQ(again.code, 200) << again.body;
        EXPECT_EQ(StringIn(BodyOf(again), "status"), "signed_in");
        EXPECT_FALSE(BodyOf(again).Get<Json::JsonObject>().at("new_account").Get<bool>());
        EXPECT_TRUE(f.SignedIn());
    });
}

TEST(ExternalSignInEndpointTest, ACodeMadeForOneStudioDoesNotWorkOnAnother) {
    WithFixture("ExternalOtherStudio", [](Fixture& f) {
        f.UseTwoSites();
        // A code made for the platform site (as if for another studio).
        const std::string code = f.AddCode("google", "g-1", "pat@example.com", true, kPlatformSite);
        crow::response resp = f.Finish(Body({ {"code", Json::Value(code)},
                                              {"first_name", Json::Value("Pat")},
                                              {"last_name", Json::Value("Lee")} }), kStudioSite);
        EXPECT_EQ(resp.code, 400);
        EXPECT_FALSE(f.SignedIn());
    });
}

// ---- providers -------------------------------------------------------------

TEST(ExternalSignInEndpointTest, ProvidersListsWhatTheSiteHasTurnedOn) {
    WithFixture("ExternalProviders", [](Fixture& f) {
        auto providers = [&]() {
            crow::response resp = f.Send(crow::HTTPMethod::Get, "/api/external_sign_in/providers");
            EXPECT_EQ(resp.code, 200);
            std::vector<std::string> names;
            const Json::Value body = BodyOf(resp);
            for (const Json::Value& item : *body.Get<Json::JsonObject>().at("providers").TryGetArray()) {
                names.push_back(item.Get<std::string>());
            }
            return names;
        };
        EXPECT_EQ(providers(), (std::vector<std::string>{ "google", "microsoft" }));
        f.helper.GetSecretsHelper()->AddSecret(f.transaction, Secrets::kExternalSignIn, "microsoft");
        EXPECT_EQ(providers(), (std::vector<std::string>{ "microsoft" }));
        f.helper.GetSecretsHelper()->AddSecret(f.transaction, Secrets::kExternalSignIn, "off");
        EXPECT_TRUE(providers().empty());
    });
}

// ---- start and return refusals --------------------------------------------

TEST(ExternalSignInEndpointTest, StartAnswersTheSameWhateverWasWrong) {
    WithFixture("ExternalStartRefused", [](Fixture& f) {
        f.helper.GetSecretsHelper()->AddSecret(f.transaction, Secrets::kExternalSignIn, "google");
        const std::string site = std::string(EndpointTestHelper::kDefaultTestSiteKey);
        for (const std::string& query : {
                 std::string(""),
                 "?provider=apple&site=" + site,
                 "?provider=microsoft&site=" + site,   // not turned on
                 std::string("?provider=google&site=no-such-site") }) {
            crow::response resp = f.Send(crow::HTTPMethod::Get, "/api/external_sign_in/start", query);
            EXPECT_EQ(resp.code, 400) << query;
            EXPECT_THAT(resp.body, ::testing::Not(HasSubstr("site"))) << "tells nothing about which sites exist";
            EXPECT_TRUE(resp.get_header_value("Location").empty()) << query;
        }
        EXPECT_EQ(f.Send(crow::HTTPMethod::Get, "/api/external_sign_in/start",
                         "?provider=google&site=" + site).code, 302);
    });
}

TEST(ExternalSignInEndpointTest, ReturnWithNoStateCookieIsRefusedAndSendsNoOneAnywhere) {
    WithFixture("ExternalReturnNoCookie", [](Fixture& f) {
        crow::response resp = f.Send(crow::HTTPMethod::Get, "/api/external_sign_in/return",
                                     "?code=abc&state=def");
        EXPECT_EQ(resp.code, 400);
        EXPECT_TRUE(resp.get_header_value("Location").empty());
    });
}

TEST(ExternalSignInEndpointTest, AProviderErrorSendsThePersonBackToTheStudioWithAnErrorWord) {
    WithFixture("ExternalReturnCancelled", [](Fixture& f) {
        const std::string site = std::string(EndpointTestHelper::kDefaultTestSiteKey);
        crow::response start = f.Send(crow::HTTPMethod::Get, "/api/external_sign_in/start",
                                      "?provider=google&site=" + site);
        ASSERT_EQ(start.code, 302);
        const std::string toProvider = start.get_header_value("Location");
        const std::string state =
            Auth::ParseFormEncoded(toProvider.substr(toProvider.find('?') + 1)).at("state");

        crow::response resp = f.Send(crow::HTTPMethod::Get, "/api/external_sign_in/return",
                                     "?error=access_denied&state=" + state);

        ASSERT_EQ(resp.code, 302);
        EXPECT_EQ(resp.get_header_value("Location"), std::string(kStudioBase) + "/external-sign-in?error=cancelled");
    });
}

// ---- finish ---------------------------------------------------------------

TEST(ExternalSignInEndpointTest, FinishNeedsABodyAndACode) {
    WithFixture("ExternalFinishValidation", [](Fixture& f) {
        EXPECT_EQ(f.Send(crow::HTTPMethod::Post, "/api/external_sign_in/finish").code, 400);
        EXPECT_EQ(f.Finish(Body({})).code, 400);
        EXPECT_EQ(f.Finish(Body({ {"code", Json::Value("")} })).code, 400);
        EXPECT_EQ(f.Finish(Body({ {"code", Json::Value(7)} })).code, 400);
    });
}

TEST(ExternalSignInEndpointTest, AnUnknownCodeIsRefusedAndCountsAgainstTheAddress) {
    WithFixture("ExternalFinishUnknown", [](Fixture& f) {
        crow::response resp = f.Finish(Body({ {"code", Json::Value("no-such-code")} }));
        EXPECT_EQ(resp.code, 400);
        EXPECT_FALSE(f.SignedIn());
        EXPECT_EQ(f.EventCount(DbSchema::kAuthEventsKindLoginFailure), 1);
    });
}

TEST(ExternalSignInEndpointTest, TooManyBadCodesFromOneAddressAreStopped) {
    WithFixture("ExternalFinishRateLimit", [](Fixture& f) {
        f.helper.GetSecretsHelper()->AddSecret(f.transaction, Secrets::kAuthLoginMaxFailuresPerIpPerWindow, "3");
        for (int i = 0; i < 3; ++i) {
            EXPECT_EQ(f.Finish(Body({ {"code", Json::Value("guess-" + std::to_string(i))} })).code, 400);
        }
        EXPECT_EQ(f.Finish(Body({ {"code", Json::Value("guess-4")} })).code, 429);
        // Another address is not held up.
        EXPECT_EQ(f.Finish(Body({ {"code", Json::Value("guess-5")} }), "", "203.0.113.9").code, 400);
    });
}

TEST(ExternalSignInEndpointTest, AGoogleSignInOfAnExistingAccountSignsItInAndLinks) {
    WithFixture("ExternalFinishGoogleExisting", [](Fixture& f) {
        const int64_t personId = f.AddPerson("alice@example.com");
        const std::string code = f.AddCode("google", "g-alice", "alice@example.com", true);

        crow::response resp = f.Finish(Body({ {"code", Json::Value(code)} }));

        ASSERT_EQ(resp.code, 200) << resp.body;
        EXPECT_EQ(StringIn(BodyOf(resp), "status"), "signed_in");
        EXPECT_FALSE(BodyOf(resp).Get<Json::JsonObject>().at("new_account").Get<bool>());
        EXPECT_TRUE(f.SignedIn());
        EXPECT_EQ(TableHelpers::PersonExternalLogins(f.testDb.GetDatabaseHelper())
                      .CountForPerson(f.transaction, personId), 1);
        const KeyValueTable event = f.transaction.RunSqlStatementReturningKeyValueTableArray(
            "SELECT detail_json FROM auth_events WHERE kind = 'login_success'")[0];
        EXPECT_THAT(event.at("detail_json"), HasSubstr("google"));
    });
}

TEST(ExternalSignInEndpointTest, AMicrosoftEmailMatchAsksForThePasswordAndSignsNoOneInWithoutIt) {
    WithFixture("ExternalFinishMicrosoftPassword", [](Fixture& f) {
        const int64_t personId = f.AddPerson("alice@example.com");
        const std::string code = f.AddCode("microsoft", "tid.oid", "alice@example.com", false);

        crow::response ask = f.Finish(Body({ {"code", Json::Value(code)} }));
        ASSERT_EQ(ask.code, 200) << ask.body;
        EXPECT_EQ(StringIn(BodyOf(ask), "status"), "password_required");
        EXPECT_EQ(StringIn(BodyOf(ask), "email"), "alice@example.com");
        EXPECT_EQ(StringIn(BodyOf(ask), "provider"), "microsoft");
        EXPECT_FALSE(f.SignedIn());

        crow::response wrong = f.Finish(Body({ {"code", Json::Value(code)},
                                               {"password", Json::Value("not-the-password")} }));
        EXPECT_EQ(wrong.code, 401);
        EXPECT_FALSE(f.SignedIn());

        crow::response right = f.Finish(Body({ {"code", Json::Value(code)},
                                               {"password", Json::Value("right-password")} }));
        ASSERT_EQ(right.code, 200) << right.body;
        EXPECT_EQ(StringIn(BodyOf(right), "status"), "signed_in");
        EXPECT_TRUE(f.SignedIn());
        EXPECT_EQ(TableHelpers::PersonExternalLogins(f.testDb.GetDatabaseHelper())
                      .CountForPerson(f.transaction, personId), 1);
    });
}

TEST(ExternalSignInEndpointTest, AMicrosoftNewAccountGetsAVerificationEmailAndNoSession) {
    WithFixture("ExternalFinishMicrosoftNew", [](Fixture& f) {
        const std::string code = f.AddCode("microsoft", "tid.oid", "new@example.com", false);

        crow::response resp = f.Finish(Body({ {"code", Json::Value(code)},
                                              {"first_name", Json::Value("Nia")},
                                              {"last_name", Json::Value("Park")} }));

        ASSERT_EQ(resp.code, 200) << resp.body;
        EXPECT_EQ(StringIn(BodyOf(resp), "status"), "verify_email");
        EXPECT_FALSE(f.SignedIn());
        ASSERT_EQ(f.helper.GetMailHelper()->GetMessages().size(), 1u);
        EXPECT_EQ(f.helper.GetMailHelper()->GetMessages()[0].GetTo()[0].address, "new@example.com");
    });
}

TEST(ExternalSignInEndpointTest, ANewAccountRunsThePostRegisterHookButASignInDoesNot) {
    WithFixture("ExternalFinishHook", [](Fixture& f) {
        auto hook = std::make_shared<PostRegisterHook>();
        std::vector<std::string> registered;
        hook->onRegistered = [&](EndpointAuthHelper&, Transaction&, std::int64_t, std::string_view email) {
            registered.emplace_back(email);
        };
        f.helper.GetWebApp().SetService<PostRegisterHook>(hook);

        const std::string newCode = f.AddCode("google", "g-new", "new@example.com", true);
        ASSERT_EQ(f.Finish(Body({ {"code", Json::Value(newCode)},
                                  {"first_name", Json::Value("Nia")},
                                  {"last_name", Json::Value("Park")} })).code, 200);
        f.AddPerson("alice@example.com");
        ASSERT_EQ(f.Finish(Body({ {"code", Json::Value(f.AddCode("google", "g-a", "alice@example.com", true))} })).code, 200);

        EXPECT_EQ(registered, std::vector<std::string>{ "new@example.com" });
    });
}

TEST(ExternalSignInEndpointTest, AnAccountTheAppSaysMayNotSignInIsRefused) {
    WithFixture("ExternalFinishGuard", [](Fixture& f) {
        f.helper.GetWebApp().SetService<Auth::ExternalSignInPersonGuard>(
            std::make_shared<Auth::ExternalSignInPersonGuard>(
                [](Transaction&, int64_t) { return false; }));
        f.AddPerson("alice@example.com");
        const std::string code = f.AddCode("google", "g-alice", "alice@example.com", true);

        crow::response resp = f.Finish(Body({ {"code", Json::Value(code)} }));

        EXPECT_EQ(resp.code, 401);
        EXPECT_FALSE(f.SignedIn());
    });
}

TEST(ExternalSignInEndpointTest, AFailedFinishIsAnAuthEventNamingTheProvider) {
    WithFixture("ExternalFinishFailureEvent", [](Fixture& f) {
        f.AddPerson("alice@example.com");
        const std::string code = f.AddCode("microsoft", "tid.oid", "alice@example.com", false);
        EXPECT_EQ(f.Finish(Body({ {"code", Json::Value(code)}, {"password", Json::Value("wrong")} })).code, 401);

        EXPECT_EQ(f.EventCount(DbSchema::kAuthEventsKindLoginFailure), 1);
        const KeyValueTable event = f.transaction.RunSqlStatementReturningKeyValueTableArray(
            "SELECT detail_json FROM auth_events WHERE kind = 'login_failure'")[0];
        EXPECT_THAT(event.at("detail_json"), HasSubstr("microsoft"));
    });
}

}  // namespace
}  // namespace Endpoints
