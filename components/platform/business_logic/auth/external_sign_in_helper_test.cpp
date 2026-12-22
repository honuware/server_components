#include "business_logic/auth/external_sign_in_helper.h"

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include "business_logic/auth/external_login_linker.h"
#include "business_logic/auth/form_encoding.h"
#include "db_schema/external_login_codes.h"
#include "db_schema/person_external_logins.h"
#include "sql_util/table_helpers/external_login_codes.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/test_transaction_provider.h"
#include "util/clock.h"
#include "util/http/http_client_test_util.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"

// VAMP Phase 22.3: the shared sign-in address, tested against the stand-in
// Google and Microsoft. Nothing here reaches a real provider.

namespace Auth {
namespace {

using ::testing::HasSubstr;
using ::testing::StartsWith;

constexpr const char* kAddress = "https://signin.example.com";
constexpr const char* kStudioKey = "studio-a";
constexpr const char* kStudioBase = "https://studio-a.example.com";

// Moves the clock `Util::NowUs` reads, and puts it back.
struct ClockShift {
    explicit ClockShift(int64_t offsetUs) { Util::SetTestClockOffsetUs(offsetUs); }
    ~ClockShift() { Util::SetTestClockOffsetUs(0); }
};

struct Fixture {
    TestDatabaseUtil& testDb;
    Transaction& transaction;
    Secrets::Test::SecretsHelperTestPtr platformSecrets = Secrets::Test::MakeTestSecretsHelper();
    Secrets::Test::SecretsHelperTestPtr studioSecrets = Secrets::Test::MakeTestSecretsHelper();
    std::shared_ptr<StandInIdentityProvider> standIn = std::make_shared<StandInIdentityProvider>();
    Http::Test::TestHttpClientPtr http = Http::Test::MakeTestHttpClient();
    ExternalSignInHelper helper;
    SignInSite platform;
    SignInSite studio;
    StudioLookup lookup;
    TableHelpers::ExternalLoginCodes codes;
    bool studioExists = true;
    // The browser's binding cookie on the studio, and the hash Start is sent.
    std::string browserBinding = NewBrowserBinding();
    std::string bindingHash = HashBrowserBinding(browserBinding);

    Fixture(TestDatabaseUtil& db, Transaction& txn)
        : testDb(db), transaction(txn),
          helper(http, standIn),
          platform{ "platform", MakeTestTransactionProvider(txn), db.GetDatabaseHelper(), platformSecrets },
          studio{ kStudioKey, MakeTestTransactionProvider(txn), db.GetDatabaseHelper(), studioSecrets },
          codes(db.GetDatabaseHelper()) {
        http->SetResponseHandler([this](const Http::HttpRequest& request) {
            return standIn->Handle(request);
        });
        lookup = [this](std::string_view siteKey) -> std::optional<SignInSite> {
            if (studioExists && siteKey == kStudioKey) return studio;
            return std::nullopt;
        };
        platformSecrets->AddSecretTest(Secrets::kExternalSignInAddress, kAddress);
        platformSecrets->AddSecretTest(Secrets::kExternalSignInGoogleClientId, "google-client");
        platformSecrets->AddSecretTest(Secrets::kExternalSignInGoogleClientSecret, "google-secret");
        platformSecrets->AddSecretTest(Secrets::kExternalSignInMicrosoftClientId, "microsoft-client");
        platformSecrets->AddSecretTest(Secrets::kExternalSignInMicrosoftClientSecret, "microsoft-secret");
        studioSecrets->AddSecretTest(Secrets::kExternalSignIn, "both");
        studioSecrets->AddSecretTest(Secrets::kWebsiteAddressLogin, std::string(kStudioBase) + "/");
    }

    static std::map<std::string, std::string> QueryOf(const std::string& url) {
        const size_t question = url.find('?');
        return ParseFormEncoded(question == std::string::npos ? "" : url.substr(question + 1));
    }

    // Starts and signs in as `identity` at the stand-in; returns the query the
    // browser comes back to the shared address with.
    struct Started {
        ExternalSignInStart start;
        std::map<std::string, std::string> returnQuery;
    };
    Started StartAndSignIn(const std::string& provider, const StandInIdentity& identity) {
        Started started;
        started.start = helper.Start(platform, lookup, provider, kStudioKey, bindingHash);
        EXPECT_TRUE(started.start.ok) << started.start.error;
        const std::string redirect =
            standIn->Complete(provider, QueryOf(started.start.redirectUrl), identity);
        EXPECT_FALSE(redirect.empty());
        started.returnQuery = QueryOf(redirect);
        return started;
    }

    ExternalSignInReturn Return(const Started& started) {
        return helper.Return(platform, lookup, started.start.stateCookie, started.returnQuery);
    }

    static std::string CodeIn(const std::string& redirectUrl) {
        return QueryOf(redirectUrl)["code"];
    }

    KeyValueTable CodeRow(const std::string& code, const std::string& site = kStudioKey) {
        return codes.FindLive(transaction, HashExternalLoginCode(code, bindingHash), site);
    }

    int64_t CodeCount() {
        return std::stoll(transaction.RunSqlStatementReturningOneValue(
            "SELECT count(*) FROM external_login_codes"));
    }
};

StandInIdentity Pat() {
    StandInIdentity identity;
    identity.email = "pat@example.com";
    identity.subject = "pat-subject";
    identity.firstName = "Pat";
    identity.lastName = "Lee";
    return identity;
}

template <typename Body>
void WithFixture(const char* name, Body body) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction(name, [&](Transaction& transaction) {
        Fixture fixture(testDb, transaction);
        body(fixture);
    });
}

TEST(ExternalSignInHelperTest, TheSettingNamesTheProvidersATurnedOn) {
    using Providers = std::vector<std::string>;
    EXPECT_EQ(ExternalSignInHelper::ProvidersFromSetting("off"), Providers{});
    EXPECT_EQ(ExternalSignInHelper::ProvidersFromSetting(""), Providers{});
    EXPECT_EQ(ExternalSignInHelper::ProvidersFromSetting("facebook"), Providers{});
    EXPECT_EQ(ExternalSignInHelper::ProvidersFromSetting("google"), Providers{ "google" });
    EXPECT_EQ(ExternalSignInHelper::ProvidersFromSetting("microsoft"), Providers{ "microsoft" });
    EXPECT_EQ(ExternalSignInHelper::ProvidersFromSetting("both"),
              (Providers{ "google", "microsoft" }));
    EXPECT_TRUE(ExternalSignInHelper::IsKnownProvider("google"));
    EXPECT_FALSE(ExternalSignInHelper::IsKnownProvider("apple"));
}

TEST(ExternalSignInHelperTest, EnabledProvidersReadsTheStudiosOwnSetting) {
    WithFixture("SignInHelperEnabled", [](Fixture& f) {
        EXPECT_EQ(f.helper.EnabledProviders(f.studio).size(), 2u);
        f.studioSecrets->AddSecretTest(Secrets::kExternalSignIn, "microsoft");
        EXPECT_EQ(f.helper.EnabledProviders(f.studio), std::vector<std::string>{ "microsoft" });
        f.studioSecrets->AddSecretTest(Secrets::kExternalSignIn, "off");
        EXPECT_TRUE(f.helper.EnabledProviders(f.studio).empty());
    });
}

TEST(ExternalSignInHelperTest, StartSendsThePersonToTheProviderWithStateNonceAndPkce) {
    WithFixture("SignInHelperStart", [](Fixture& f) {
        ExternalSignInStart start = f.helper.Start(f.platform, f.lookup, "google", kStudioKey, f.bindingHash);

        ASSERT_TRUE(start.ok) << start.error;
        EXPECT_THAT(start.redirectUrl,
                    StartsWith(std::string(kAddress) + StandInIdentityProvider::AuthorizePath("google") + "?"));
        auto query = Fixture::QueryOf(start.redirectUrl);
        EXPECT_EQ(query.at("response_type"), "code");
        EXPECT_EQ(query.at("client_id"), "google-client");
        EXPECT_EQ(query.at("redirect_uri"), std::string(kAddress) + "/api/external_sign_in/return");
        EXPECT_EQ(query.at("code_challenge_method"), "S256");
        EXPECT_GE(query.at("state").size(), 20u);
        EXPECT_GE(query.at("nonce").size(), 20u);
        EXPECT_GE(query.at("code_challenge").size(), 40u);
        EXPECT_NE(query.at("state"), query.at("nonce"));
        EXPECT_FALSE(start.stateCookie.empty());
        // The verifier and nonce are in the cookie, not in the address.
        EXPECT_THAT(start.redirectUrl, ::testing::Not(HasSubstr("code_verifier")));
    });
}

TEST(ExternalSignInHelperTest, EachStartHasItsOwnStateAndNonce) {
    WithFixture("SignInHelperStartTwice", [](Fixture& f) {
        auto first = Fixture::QueryOf(f.helper.Start(f.platform, f.lookup, "google", kStudioKey, f.bindingHash).redirectUrl);
        auto second = Fixture::QueryOf(f.helper.Start(f.platform, f.lookup, "google", kStudioKey, f.bindingHash).redirectUrl);
        EXPECT_NE(first.at("state"), second.at("state"));
        EXPECT_NE(first.at("nonce"), second.at("nonce"));
        EXPECT_NE(first.at("code_challenge"), second.at("code_challenge"));
    });
}

TEST(ExternalSignInHelperTest, AMicrosoftStartAsksForTheQueryResponseMode) {
    WithFixture("SignInHelperStartMicrosoft", [](Fixture& f) {
        ExternalSignInStart start = f.helper.Start(f.platform, f.lookup, "microsoft", kStudioKey, f.bindingHash);
        ASSERT_TRUE(start.ok) << start.error;
        auto query = Fixture::QueryOf(start.redirectUrl);
        EXPECT_EQ(query.at("client_id"), "microsoft-client");
        EXPECT_EQ(query.at("response_mode"), "query");
    });
}

TEST(ExternalSignInHelperTest, TheRealProvidersAddressesAreUsedWithoutAStandIn) {
    WithFixture("SignInHelperRealAddresses", [](Fixture& f) {
        ExternalSignInHelper real(f.http, nullptr);
        EXPECT_THAT(real.Start(f.platform, f.lookup, "google", kStudioKey, f.bindingHash).redirectUrl,
                    StartsWith("https://accounts.google.com/o/oauth2/v2/auth?"));
        EXPECT_THAT(real.Start(f.platform, f.lookup, "microsoft", kStudioKey, f.bindingHash).redirectUrl,
                    StartsWith("https://login.microsoftonline.com/common/oauth2/v2.0/authorize?"));
    });
}

TEST(ExternalSignInHelperTest, StartRefusesWhatItShouldNotSend) {
    WithFixture("SignInHelperStartRefused", [](Fixture& f) {
        EXPECT_FALSE(f.helper.Start(f.platform, f.lookup, "apple", kStudioKey, f.bindingHash).ok);
        EXPECT_FALSE(f.helper.Start(f.platform, f.lookup, "google", "no-such-studio", f.bindingHash).ok);
        EXPECT_FALSE(f.helper.Start(f.platform, f.lookup, "google", "", f.bindingHash).ok);

        f.studioSecrets->AddSecretTest(Secrets::kExternalSignIn, "google");
        EXPECT_TRUE(f.helper.Start(f.platform, f.lookup, "google", kStudioKey, f.bindingHash).ok);
        ExternalSignInStart notOn = f.helper.Start(f.platform, f.lookup, "microsoft", kStudioKey, f.bindingHash);
        EXPECT_FALSE(notOn.ok);
        EXPECT_THAT(notOn.error, HasSubstr("not turned on"));

        f.studioSecrets->AddSecretTest(Secrets::kExternalSignIn, "off");
        EXPECT_FALSE(f.helper.Start(f.platform, f.lookup, "google", kStudioKey, f.bindingHash).ok);
    });
}

TEST(ExternalSignInHelperTest, StartRefusesWhenThePlatformIsNotSetUp) {
    WithFixture("SignInHelperStartNotSetUp", [](Fixture& f) {
        f.platformSecrets->AddSecretTest(Secrets::kExternalSignInGoogleClientId, "");
        ExternalSignInStart noClient = f.helper.Start(f.platform, f.lookup, "google", kStudioKey, f.bindingHash);
        EXPECT_FALSE(noClient.ok);
        EXPECT_THAT(noClient.error, HasSubstr("google"));
        EXPECT_TRUE(f.helper.Start(f.platform, f.lookup, "microsoft", kStudioKey, f.bindingHash).ok);

        f.platformSecrets->AddSecretTest(Secrets::kExternalSignInMicrosoftClientSecret, "");
        EXPECT_FALSE(f.helper.Start(f.platform, f.lookup, "microsoft", kStudioKey, f.bindingHash).ok);

        f.platformSecrets->AddSecretTest(Secrets::kExternalSignInAddress, "");
        ExternalSignInStart noAddress = f.helper.Start(f.platform, f.lookup, "microsoft", kStudioKey, f.bindingHash);
        EXPECT_FALSE(noAddress.ok);
    });
}

TEST(ExternalSignInHelperTest, AWholeSignInEndsWithAOneTimeCodeInTheStudiosDatabase) {
    WithFixture("SignInHelperWholeFlow", [](Fixture& f) {
        Fixture::Started started = f.StartAndSignIn("google", Pat());

        ExternalSignInReturn result = f.Return(started);

        ASSERT_TRUE(result.ok) << result.error;
        EXPECT_TRUE(result.studioKnown);
        EXPECT_THAT(result.redirectUrl, StartsWith(std::string(kStudioBase) + "/external-sign-in?code="));
        const std::string code = Fixture::CodeIn(result.redirectUrl);
        KeyValueTable row = f.CodeRow(code);
        ASSERT_FALSE(row.empty());
        EXPECT_EQ(row.at("provider"), "google");
        EXPECT_EQ(row.at("subject"), "pat-subject");
        EXPECT_EQ(row.at("email"), "pat@example.com");
        EXPECT_EQ(row.at("email_verified"), "t");
        EXPECT_EQ(row.at("first_name"), "Pat");
        EXPECT_EQ(row.at("last_name"), "Lee");
        EXPECT_EQ(row.at("site_key"), kStudioKey);
        // Only a hash is stored, and the code is for that site alone.
        EXPECT_NE(row.at("code_hash"), code);
        EXPECT_TRUE(f.CodeRow(code, "another-studio").empty());
    });
}

TEST(ExternalSignInHelperTest, TheTokenSwapIsServerToServerWithTheSecretAndThePkceVerifier) {
    WithFixture("SignInHelperTokenRequest", [](Fixture& f) {
        Fixture::Started started = f.StartAndSignIn("google", Pat());
        f.http->ClearRequests();
        ASSERT_TRUE(f.Return(started).ok);

        const Http::HttpRequest* token = nullptr;
        for (const Http::HttpRequest& request : f.http->GetRequests()) {
            if (request.method == "POST") token = &request;
        }
        ASSERT_NE(token, nullptr);
        EXPECT_EQ(token->url, std::string(kAddress) + StandInIdentityProvider::TokenPath("google"));
        auto form = ParseFormEncoded(token->body);
        EXPECT_EQ(form.at("grant_type"), "authorization_code");
        EXPECT_EQ(form.at("client_id"), "google-client");
        EXPECT_EQ(form.at("client_secret"), "google-secret");
        EXPECT_EQ(form.at("redirect_uri"), std::string(kAddress) + "/api/external_sign_in/return");
        EXPECT_GE(form.at("code_verifier").size(), 40u);
        EXPECT_GT(token->timeoutMilliseconds, 0);
        EXPECT_GT(token->maxResponseBytes, 0u);
        EXPECT_FALSE(token->webOnly) << "the stand-in is on a private address";
    });
}

TEST(ExternalSignInHelperTest, AGoogleIdentityKeepsItsSubjectAndVerifiedEmail) {
    WithFixture("SignInHelperGoogleIdentity", [](Fixture& f) {
        StandInIdentity identity = Pat();
        identity.emailVerified = false;
        Fixture::Started started = f.StartAndSignIn("google", identity);
        ExternalSignInReturn result = f.Return(started);
        ASSERT_TRUE(result.ok) << result.error;
        EXPECT_EQ(f.CodeRow(Fixture::CodeIn(result.redirectUrl)).at("email_verified"), "f")
            << "what Google says is what is stored";
    });
}

TEST(ExternalSignInHelperTest, AMicrosoftIdentityIsKeyedByTenantAndObjectAndNeverVerified) {
    WithFixture("SignInHelperMicrosoftIdentity", [](Fixture& f) {
        StandInIdentity identity = Pat();
        identity.emailVerified = true;  // the stand-in's Microsoft has no such claim anyway
        identity.tenantId = "11111111-2222-3333-4444-555555555555";
        Fixture::Started started = f.StartAndSignIn("microsoft", identity);

        ExternalSignInReturn result = f.Return(started);

        ASSERT_TRUE(result.ok) << result.error;
        KeyValueTable row = f.CodeRow(Fixture::CodeIn(result.redirectUrl));
        EXPECT_EQ(row.at("provider"), "microsoft");
        EXPECT_EQ(row.at("subject"), "11111111-2222-3333-4444-555555555555.pat-subject");
        EXPECT_EQ(row.at("email_verified"), "f");
    });
}

TEST(ExternalSignInHelperTest, AMicrosoftTokenWithNoEmailFallsBackToThePreferredUsername) {
    WithFixture("SignInHelperMicrosoftUsername", [](Fixture& f) {
        Json::JsonObject overrides;
        overrides["email"] = Json::Value(nullptr);
        overrides["preferred_username"] = Json::Value("pat@contoso.example");
        f.standIn->OverrideClaims(overrides);
        Fixture::Started started = f.StartAndSignIn("microsoft", Pat());

        ExternalSignInReturn result = f.Return(started);

        ASSERT_TRUE(result.ok) << result.error;
        EXPECT_EQ(f.CodeRow(Fixture::CodeIn(result.redirectUrl)).at("email"), "pat@contoso.example");
    });
}

TEST(ExternalSignInHelperTest, ATokenWithOnlyAFullNameIsSplitIntoFirstAndLast) {
    WithFixture("SignInHelperNameSplit", [](Fixture& f) {
        Json::JsonObject overrides;
        overrides["given_name"] = Json::Value(nullptr);
        overrides["family_name"] = Json::Value(nullptr);
        overrides["name"] = Json::Value("Mary Ann van Dyke");
        f.standIn->OverrideClaims(overrides);
        Fixture::Started started = f.StartAndSignIn("google", Pat());

        ExternalSignInReturn result = f.Return(started);

        ASSERT_TRUE(result.ok) << result.error;
        KeyValueTable row = f.CodeRow(Fixture::CodeIn(result.redirectUrl));
        EXPECT_EQ(row.at("first_name"), "Mary Ann van");
        EXPECT_EQ(row.at("last_name"), "Dyke");
    });
}

// Every way Return can be refused, and what each leaves behind: no code.
void ExpectRefusedWithNoCode(Fixture& f, const ExternalSignInReturn& result,
                             const std::string& errorWord, const char* why) {
    EXPECT_FALSE(result.ok) << why;
    EXPECT_TRUE(result.studioKnown) << why;
    EXPECT_EQ(result.redirectUrl, std::string(kStudioBase) + "/external-sign-in?error=" + errorWord) << why;
    EXPECT_EQ(f.CodeCount(), 0) << why;
}

TEST(ExternalSignInHelperTest, AStateThatIsNotTheCookiesIsRefused) {
    WithFixture("SignInHelperBadState", [](Fixture& f) {
        Fixture::Started started = f.StartAndSignIn("google", Pat());
        started.returnQuery["state"] = "someone-elses-state";
        ExpectRefusedWithNoCode(f, f.Return(started), "failed", "wrong state");

        Fixture::Started missing = f.StartAndSignIn("google", Pat());
        missing.returnQuery.erase("state");
        ExpectRefusedWithNoCode(f, f.Return(missing), "failed", "no state");
    });
}

TEST(ExternalSignInHelperTest, AReturnWithNoCodeOrWithAProviderErrorIsRefused) {
    WithFixture("SignInHelperNoCode", [](Fixture& f) {
        Fixture::Started started = f.StartAndSignIn("google", Pat());
        started.returnQuery.erase("code");
        ExpectRefusedWithNoCode(f, f.Return(started), "failed", "no code");

        Fixture::Started declined = f.StartAndSignIn("google", Pat());
        declined.returnQuery = { {"state", declined.returnQuery.at("state")}, {"error", "access_denied"} };
        ExpectRefusedWithNoCode(f, f.Return(declined), "cancelled", "the person said no");
    });
}

TEST(ExternalSignInHelperTest, ACookieThatIsNotOursOrIsMissingLeavesNowhereToSendThePerson) {
    WithFixture("SignInHelperBadCookie", [](Fixture& f) {
        Fixture::Started started = f.StartAndSignIn("google", Pat());
        auto refusedBlind = [&](const std::string& cookie, const char* why) {
            ExternalSignInReturn result = f.helper.Return(f.platform, f.lookup, cookie, started.returnQuery);
            EXPECT_FALSE(result.ok) << why;
            EXPECT_FALSE(result.studioKnown) << why;
            EXPECT_TRUE(result.redirectUrl.empty()) << why;
        };
        refusedBlind("", "no cookie");
        refusedBlind("garbage", "no dot");
        refusedBlind("a.b", "not signed");

        // The payload changed (the site swapped for another), the signature not.
        const std::string cookie = started.start.stateCookie;
        const size_t dot = cookie.find('.');
        std::string forgedPayload;
        ASSERT_TRUE(Base64UrlDecode(cookie.substr(0, dot), forgedPayload));
        const size_t at = forgedPayload.find(kStudioKey);
        ASSERT_NE(at, std::string::npos);
        forgedPayload.replace(at, std::string(kStudioKey).size(), "studio-b");
        refusedBlind(Base64UrlEncode(forgedPayload) + cookie.substr(dot), "tampered payload");

        // Signed by a different key (another server's cookie).
        f.platformSecrets->AddSecretTest(Secrets::kExternalSignInCookieKey, "a-different-key");
        refusedBlind(cookie, "a cookie signed by another key");
        EXPECT_EQ(f.CodeCount(), 0);
    });
}

TEST(ExternalSignInHelperTest, AnOldCookieIsRefused) {
    WithFixture("SignInHelperOldCookie", [](Fixture& f) {
        Fixture::Started started = f.StartAndSignIn("google", Pat());
        ClockShift later((ExternalSignInHelper::kStateLifetimeSeconds + 60) * 1000000LL);
        ExpectRefusedWithNoCode(f, f.Return(started), "failed", "the cookie is older than ten minutes");
    });
}

TEST(ExternalSignInHelperTest, ATokenFromTheWrongKeyAudienceNonceOrIssuerIsRefused) {
    WithFixture("SignInHelperBadToken", [](Fixture& f) {
        f.standIn->SignWithUnpublishedKey(true);
        ExpectRefusedWithNoCode(f, f.Return(f.StartAndSignIn("google", Pat())), "failed", "wrong key");
        f.standIn->SignWithUnpublishedKey(false);

        for (const char* claim : { "aud", "nonce", "iss" }) {
            Json::JsonObject overrides;
            overrides[claim] = Json::Value("not-what-was-asked");
            f.standIn->OverrideClaims(overrides);
            ExpectRefusedWithNoCode(f, f.Return(f.StartAndSignIn("google", Pat())), "failed", claim);
        }

        Json::JsonObject expired;
        expired["exp"] = Json::Value(int64_t{ 1000 });
        f.standIn->OverrideClaims(expired);
        ExpectRefusedWithNoCode(f, f.Return(f.StartAndSignIn("google", Pat())), "failed", "expired");
    });
}

TEST(ExternalSignInHelperTest, AGoogleTokenWhoseIssuerHasNoSchemeIsAccepted) {
    WithFixture("SignInHelperGoogleBareIssuer", [](Fixture& f) {
        // Google's documentation: `iss` is `accounts.google.com` or
        // `https://accounts.google.com`.
        Json::JsonObject overrides;
        overrides["iss"] = Json::Value("accounts.google.com");
        f.standIn->OverrideClaims(overrides);

        ExternalSignInReturn result = f.Return(f.StartAndSignIn("google", Pat()));

        ASSERT_TRUE(result.ok) << result.error;
        EXPECT_THAT(result.redirectUrl, StartsWith(std::string(kStudioBase) + "/external-sign-in?code="));
    });
}

TEST(ExternalSignInHelperTest, AMicrosoftTokenWithAGoogleStyleIssuerIsRefused) {
    WithFixture("SignInHelperMicrosoftBareIssuer", [](Fixture& f) {
        Json::JsonObject overrides;
        overrides["iss"] = Json::Value("accounts.google.com");
        f.standIn->OverrideClaims(overrides);
        ExpectRefusedWithNoCode(
            f, f.Return(f.StartAndSignIn("microsoft", Pat())), "failed", "iss");
    });
}

TEST(ExternalSignInHelperTest, AMicrosoftTokenWithNoTenantOrObjectIdIsRefused) {
    WithFixture("SignInHelperMicrosoftNoOid", [](Fixture& f) {
        Json::JsonObject overrides;
        overrides["oid"] = Json::Value(nullptr);
        f.standIn->OverrideClaims(overrides);
        ExpectRefusedWithNoCode(f, f.Return(f.StartAndSignIn("microsoft", Pat())), "failed", "no oid");
    });
}

TEST(ExternalSignInHelperTest, AProviderCodeCanBeSwappedOnlyOnce) {
    WithFixture("SignInHelperReplay", [](Fixture& f) {
        Fixture::Started started = f.StartAndSignIn("google", Pat());
        ASSERT_TRUE(f.Return(started).ok);
        // The same address visited again (a back button, a replay).
        ExternalSignInReturn replay = f.Return(started);
        EXPECT_FALSE(replay.ok);
        EXPECT_THAT(replay.redirectUrl, HasSubstr("error=failed"));
        EXPECT_EQ(f.CodeCount(), 1);
    });
}

TEST(ExternalSignInHelperTest, AFailingProviderIsRefusedNotCrashed) {
    WithFixture("SignInHelperProviderDown", [](Fixture& f) {
        Fixture::Started started = f.StartAndSignIn("google", Pat());
        f.http->SetResponseHandler([](const Http::HttpRequest&) {
            Http::HttpResponse response;
            response.statusCode = 500;
            return response;
        });
        ExpectRefusedWithNoCode(f, f.Return(started), "failed", "the token endpoint is down");

        f.http->ClearResponseHandler();
        f.http->QueueError("connection refused");
        Fixture::Started again = f.StartAndSignIn("google", Pat());
        ExpectRefusedWithNoCode(f, f.Return(again), "failed", "no connection");
    });
}

TEST(ExternalSignInHelperTest, AProviderTheStudioTurnedOffMidwayIsRefused) {
    WithFixture("SignInHelperTurnedOff", [](Fixture& f) {
        Fixture::Started started = f.StartAndSignIn("google", Pat());
        f.studioSecrets->AddSecretTest(Secrets::kExternalSignIn, "microsoft");
        ExpectRefusedWithNoCode(f, f.Return(started), "failed", "turned off after the start");
    });
}

TEST(ExternalSignInHelperTest, AStudioThatIsGoneOrHasNoAddressLeavesNowhereToSendThePerson) {
    WithFixture("SignInHelperStudioGone", [](Fixture& f) {
        Fixture::Started started = f.StartAndSignIn("google", Pat());
        f.studioExists = false;
        ExternalSignInReturn gone = f.Return(started);
        EXPECT_FALSE(gone.ok);
        EXPECT_FALSE(gone.studioKnown);

        f.studioExists = true;
        f.studioSecrets->AddSecretTest(Secrets::kWebsiteAddressLogin, "");
        ExternalSignInReturn noAddress = f.Return(started);
        EXPECT_FALSE(noAddress.ok);
        EXPECT_FALSE(noAddress.studioKnown);
        EXPECT_EQ(f.CodeCount(), 0);
    });
}

TEST(ExternalSignInHelperTest, StartRefusesASignInWithNoBrowserBinding) {
    WithFixture("SignInHelperStartNoBinding", [](Fixture& f) {
        for (const std::string& hash : {
                 std::string(""),
                 std::string("short"),
                 f.bindingHash.substr(1),
                 f.bindingHash + "A",
                 "." + f.bindingHash.substr(1) }) {
            ExternalSignInStart start = f.helper.Start(f.platform, f.lookup, "google", kStudioKey, hash);
            EXPECT_FALSE(start.ok) << hash;
            EXPECT_TRUE(start.redirectUrl.empty()) << hash;
            EXPECT_TRUE(start.stateCookie.empty()) << hash;
        }
        EXPECT_TRUE(f.helper.Start(f.platform, f.lookup, "google", kStudioKey, f.bindingHash).ok);
    });
}

TEST(ExternalSignInHelperTest, TheCodeIsStoredUnderTheBrowserBindingTheSignInStartedWith) {
    WithFixture("SignInHelperCodeBound", [](Fixture& f) {
        Fixture::Started started = f.StartAndSignIn("microsoft", Pat());
        ExternalSignInReturn result = f.Return(started);
        ASSERT_TRUE(result.ok) << result.error;
        const std::string code = Fixture::CodeIn(result.redirectUrl);

        EXPECT_FALSE(f.CodeRow(code).empty());
        // Neither the code alone nor the code with another browser's binding finds it.
        const std::string otherBrowser = HashBrowserBinding(NewBrowserBinding());
        EXPECT_TRUE(f.codes.FindLive(
            f.transaction, HashExternalLoginCode(code, otherBrowser), kStudioKey).empty());
        EXPECT_TRUE(f.codes.FindLive(
            f.transaction, HashExternalLoginCode(code, ""), kStudioKey).empty());
    });
}

TEST(ExternalSignInHelperTest, ACodeFromTheHelperIsRefusedByTheLinkerInAnotherBrowser) {
    WithFixture("SignInHelperThenLinkerOtherBrowser", [](Fixture& f) {
        Fixture::Started started = f.StartAndSignIn("google", Pat());
        const std::string code = Fixture::CodeIn(f.Return(started).redirectUrl);

        ExternalLoginLinker linker(f.testDb.GetDatabaseHelper());
        ExternalSignInRequest request;
        request.code = code;
        request.siteKey = kStudioKey;
        request.browserBinding = NewBrowserBinding();
        request.firstName = "Pat";
        request.lastName = "Lee";
        EXPECT_EQ(linker.Finish(f.transaction, f.studioSecrets, nullptr, request).outcome,
                  ExternalSignInOutcome::InvalidCode);
        request.browserBinding = "";
        EXPECT_EQ(linker.Finish(f.transaction, f.studioSecrets, nullptr, request).outcome,
                  ExternalSignInOutcome::InvalidCode);
        EXPECT_FALSE(f.CodeRow(code).empty()) << "still good in the browser that started it";
    });
}

TEST(ExternalSignInHelperTest, TheStateCookieKeyIsMadeOnceAndKept) {
    WithFixture("SignInHelperCookieKey", [](Fixture& f) {
        EXPECT_EQ(f.platformSecrets->LookupSecretTest(Secrets::kExternalSignInCookieKey), "");
        ASSERT_TRUE(f.helper.Start(f.platform, f.lookup, "google", kStudioKey, f.bindingHash).ok);
        const std::string key = f.platformSecrets->LookupSecretTest(Secrets::kExternalSignInCookieKey);
        EXPECT_GE(key.size(), 32u);
        ASSERT_TRUE(f.helper.Start(f.platform, f.lookup, "google", kStudioKey, f.bindingHash).ok);
        EXPECT_EQ(f.platformSecrets->LookupSecretTest(Secrets::kExternalSignInCookieKey), key);
    });
}

TEST(ExternalSignInHelperTest, AServerWithNoTenancyStoresTheCodeUnderTheKeyItsFinishSees) {
    WithFixture("SignInHelperNoTenancy", [](Fixture& f) {
        // As MakeStudioLookup answers on a single-site server: its own site,
        // whose key is empty, for whatever `site=` the caller sent.
        SignInSite own = f.studio;
        own.siteKey = "";
        StudioLookup single = [own](std::string_view) -> std::optional<SignInSite> { return own; };

        ExternalSignInStart start = f.helper.Start(f.platform, single, "google", "mysite", f.bindingHash);
        ASSERT_TRUE(start.ok) << start.error;
        const std::string redirect = f.standIn->Complete(
            "google", Fixture::QueryOf(start.redirectUrl), Pat());
        ExternalSignInReturn result = f.helper.Return(
            f.platform, single, start.stateCookie, Fixture::QueryOf(redirect));

        ASSERT_TRUE(result.ok) << result.error;
        const std::string code = Fixture::CodeIn(result.redirectUrl);
        // The finish endpoint looks the code up under the server's own (empty) key.
        EXPECT_FALSE(f.CodeRow(code, "").empty());
        EXPECT_TRUE(f.CodeRow(code, "mysite").empty());
    });
}

TEST(ExternalSignInHelperTest, ACodeFromTheHelperIsOneTheLinkerAccepts) {
    WithFixture("SignInHelperThenLinker", [](Fixture& f) {
        Fixture::Started started = f.StartAndSignIn("google", Pat());
        const std::string code = Fixture::CodeIn(f.Return(started).redirectUrl);

        ExternalLoginLinker linker(f.testDb.GetDatabaseHelper());
        ExternalSignInRequest request;
        request.code = code;
        request.siteKey = kStudioKey;
        request.browserBinding = f.browserBinding;
        request.firstName = "Pat";
        request.lastName = "Lee";
        ExternalSignInResult result = linker.Finish(
            f.transaction, f.studioSecrets, nullptr, request);

        EXPECT_EQ(result.outcome, ExternalSignInOutcome::SignedIn);
        EXPECT_TRUE(result.newAccount);
        EXPECT_EQ(result.email, "pat@example.com");
    });
}

}  // namespace
}  // namespace Auth
