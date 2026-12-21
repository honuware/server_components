#include "business_logic/auth/stand_in_identity_provider.h"

#include <algorithm>
#include <cstdlib>

#include <gtest/gtest.h>
#include <gmock/gmock.h>
#include <sodium.h>

#include "business_logic/auth/form_encoding.h"
#include "business_logic/auth/id_token_verifier.h"
#include "util/clock.h"
#include "util/http/http_client_test_util.h"

// VAMP Phase 22.7: the pretend Google and Microsoft. These tests hold it to
// what the real ones do, because every other sign-in test leans on it.

namespace Auth {
namespace {

using ::testing::HasSubstr;

void SetStandInEnv(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value == nullptr ? "" : value);
#else
    if (value == nullptr) {
        unsetenv(name);
    } else {
        setenv(name, value, 1);
    }
#endif
}

struct EnvironmentScope {
    EnvironmentScope() { SetStandInEnv(kStandInSignInEnvVar, nullptr); }
    ~EnvironmentScope() { SetStandInEnv(kStandInSignInEnvVar, nullptr); }
};

std::string ChallengeFor(const std::string& verifier) {
    unsigned char digest[crypto_hash_sha256_BYTES];
    crypto_hash_sha256(
        digest, reinterpret_cast<const unsigned char*>(verifier.data()), verifier.size());
    return Base64UrlEncode(std::string_view(
        reinterpret_cast<const char*>(digest), sizeof(digest)));
}

constexpr const char* kClientId = "client-1";
constexpr const char* kRedirect = "https://signin.example.com/api/external_sign_in/return";
constexpr const char* kVerifier = "a-long-random-verifier-string-0123456789";

std::map<std::string, std::string> AuthorizeParams() {
    return {
        {"client_id", kClientId},
        {"redirect_uri", kRedirect},
        {"state", "state-1"},
        {"nonce", "nonce-1"},
        {"code_challenge", ChallengeFor(kVerifier)},
        {"code_challenge_method", "S256"},
    };
}

StandInIdentity Pat() {
    StandInIdentity identity;
    identity.email = "pat@example.com";
    identity.subject = "pat-subject";
    identity.firstName = "Pat";
    identity.lastName = "Lee";
    return identity;
}

// The code the sign-in page would hand back.
std::string CodeFrom(const std::string& redirect) {
    const size_t question = redirect.find('?');
    return ParseFormEncoded(redirect.substr(question + 1)).at("code");
}

std::string TokenForm(const std::string& code, const std::string& verifier = kVerifier,
                      const std::string& clientId = kClientId,
                      const std::string& redirect = kRedirect) {
    return BuildFormEncoded({
        {"grant_type", "authorization_code"},
        {"code", code},
        {"client_id", clientId},
        {"client_secret", "a-secret"},
        {"redirect_uri", redirect},
        {"code_verifier", verifier},
    });
}

std::string IdTokenFrom(const Http::HttpResponse& response) {
    EXPECT_EQ(response.statusCode, 200);
    return Json::Value::FromText(response.body).Get<Json::JsonObject>().at("id_token").Get<std::string>();
}

IdTokenVerifier MakeVerifier(StandInIdentityProvider& provider,
                             Http::Test::TestHttpClientPtr& http) {
    http = Http::Test::MakeTestHttpClient();
    http->SetResponseHandler([&provider](const Http::HttpRequest& request) {
        return provider.Handle(request);
    });
    return IdTokenVerifier(http, "https://signin.example.com" + StandInIdentityProvider::KeysPath());
}

IdTokenExpectations ExpectationsFor(const std::string& issuer) {
    IdTokenExpectations expectations;
    expectations.audience = kClientId;
    expectations.issuer = issuer;
    expectations.nonce = "nonce-1";
    return expectations;
}

TEST(StandInIdentityProviderTest, ASignInEndsInATokenTheVerifierAcceptsForGoogle) {
    StandInIdentityProvider provider;
    const std::string redirect = provider.Complete("google", AuthorizeParams(), Pat());
    ASSERT_THAT(redirect, ::testing::StartsWith(kRedirect));
    auto returned = ParseFormEncoded(redirect.substr(redirect.find('?') + 1));
    EXPECT_EQ(returned.at("state"), "state-1");

    Http::Test::TestHttpClientPtr http;
    IdTokenVerifier verifier = MakeVerifier(provider, http);
    VerifiedIdToken verified = verifier.Verify(
        IdTokenFrom(provider.Token("google", TokenForm(returned.at("code")))),
        ExpectationsFor("https://accounts.google.com"));
    EXPECT_EQ(verified.subject, "pat-subject");
    EXPECT_EQ(verified.email, "pat@example.com");
    EXPECT_TRUE(verified.emailVerified);
    EXPECT_EQ(verified.givenName, "Pat");
    EXPECT_EQ(verified.familyName, "Lee");
}

TEST(StandInIdentityProviderTest, AMicrosoftTokenIsShapedLikeMicrosofts) {
    StandInIdentityProvider provider;
    StandInIdentity identity = Pat();
    identity.tenantId = "9188040d-6c67-4c5b-b112-36a304b66dad";
    const std::string code = CodeFrom(provider.Complete("microsoft", AuthorizeParams(), identity));

    Http::Test::TestHttpClientPtr http;
    IdTokenVerifier verifier = MakeVerifier(provider, http);
    VerifiedIdToken verified = verifier.Verify(
        IdTokenFrom(provider.Token("microsoft", TokenForm(code))),
        ExpectationsFor("https://login.microsoftonline.com/{tid}/v2.0"));
    EXPECT_EQ(verified.tenantId, "9188040d-6c67-4c5b-b112-36a304b66dad");
    EXPECT_EQ(verified.objectId, "pat-subject");
    // `sub` is per application, not the account's id; there is no
    // email_verified claim to trust.
    EXPECT_NE(verified.subject, "pat-subject");
    EXPECT_FALSE(verified.emailVerified);
}

TEST(StandInIdentityProviderTest, ACodeWorksOnce) {
    StandInIdentityProvider provider;
    const std::string code = CodeFrom(provider.Complete("google", AuthorizeParams(), Pat()));
    EXPECT_EQ(provider.Token("google", TokenForm(code)).statusCode, 200);
    EXPECT_EQ(provider.Token("google", TokenForm(code)).statusCode, 400);
}

TEST(StandInIdentityProviderTest, ACodeIsSpentEvenByAWrongAttempt) {
    StandInIdentityProvider provider;
    const std::string code = CodeFrom(provider.Complete("google", AuthorizeParams(), Pat()));
    EXPECT_EQ(provider.Token("google", TokenForm(code, "not-the-verifier")).statusCode, 400);
    EXPECT_EQ(provider.Token("google", TokenForm(code)).statusCode, 400);
}

TEST(StandInIdentityProviderTest, TheSwapChecksPkceTheClientAndTheRedirect) {
    StandInIdentityProvider provider;
    auto fresh = [&]() { return CodeFrom(provider.Complete("google", AuthorizeParams(), Pat())); };
    EXPECT_EQ(provider.Token("google", TokenForm(fresh(), "wrong-verifier")).statusCode, 400);
    EXPECT_EQ(provider.Token("google", TokenForm(fresh(), kVerifier, "other-client")).statusCode, 400);
    EXPECT_EQ(provider.Token("google", TokenForm(fresh(), kVerifier, kClientId, "https://evil.example/")).statusCode, 400);
    EXPECT_EQ(provider.Token("microsoft", TokenForm(fresh())).statusCode, 400)
        << "a Google code is not a Microsoft one";
    EXPECT_EQ(provider.Token("google", "grant_type=authorization_code").statusCode, 400);
    EXPECT_EQ(provider.Token("google", TokenForm("no-such-code")).statusCode, 400);
}

TEST(StandInIdentityProviderTest, ASignInPageRequestThatIsIncompleteGetsNoCode) {
    StandInIdentityProvider provider;
    auto without = [&](const char* field) {
        auto params = AuthorizeParams();
        params.erase(field);
        return provider.Complete("google", params, Pat());
    };
    for (const char* field : { "client_id", "redirect_uri", "code_challenge", "code_challenge_method" }) {
        EXPECT_EQ(without(field), "") << field;
    }
    auto plain = AuthorizeParams();
    plain["code_challenge_method"] = "plain";
    EXPECT_EQ(provider.Complete("google", plain, Pat()), "");
    EXPECT_EQ(provider.Complete("facebook", AuthorizeParams(), Pat()), "");
    StandInIdentity nobody;
    EXPECT_EQ(provider.Complete("google", AuthorizeParams(), nobody), "");
}

TEST(StandInIdentityProviderTest, HandleRoutesByPath) {
    StandInIdentityProvider provider;
    Http::HttpRequest keys;
    keys.method = "GET";
    keys.url = "https://signin.example.com" + StandInIdentityProvider::KeysPath();
    Http::HttpResponse answer = provider.Handle(keys);
    EXPECT_EQ(answer.statusCode, 200);
    EXPECT_THAT(answer.body, HasSubstr(provider.Signer().KeyId()));

    const std::string code = CodeFrom(provider.Complete("google", AuthorizeParams(), Pat()));
    Http::HttpRequest token;
    token.method = "POST";
    token.url = "https://signin.example.com" + StandInIdentityProvider::TokenPath("google") + "?x=1";
    token.body = TokenForm(code);
    EXPECT_EQ(provider.Handle(token).statusCode, 200);

    Http::HttpRequest wrongMethod = token;
    wrongMethod.method = "GET";
    EXPECT_EQ(provider.Handle(wrongMethod).statusCode, 404);
    Http::HttpRequest unknown;
    unknown.method = "GET";
    unknown.url = "https://signin.example.com/somewhere/else";
    EXPECT_EQ(provider.Handle(unknown).statusCode, 404);
}

TEST(StandInIdentityProviderTest, OverriddenClaimsReachTheTokenAndNullRemovesOne) {
    StandInIdentityProvider provider;
    Json::JsonObject overrides;
    overrides["aud"] = Json::Value("someone-else");
    overrides["nonce"] = Json::Value(nullptr);
    provider.OverrideClaims(overrides);
    const std::string code = CodeFrom(provider.Complete("google", AuthorizeParams(), Pat()));

    Http::Test::TestHttpClientPtr http;
    IdTokenVerifier verifier = MakeVerifier(provider, http);
    const std::string token = IdTokenFrom(provider.Token("google", TokenForm(code)));
    try {
        verifier.Verify(token, ExpectationsFor("https://accounts.google.com"));
        FAIL() << "expected the overridden audience to be refused";
    } catch (const IdTokenError& error) {
        EXPECT_THAT(error.what(), HasSubstr("audience"));
    }
}

TEST(StandInIdentityProviderTest, ATokenSignedWithAnUnpublishedKeyIsRefused) {
    StandInIdentityProvider provider;
    provider.SignWithUnpublishedKey(true);
    const std::string code = CodeFrom(provider.Complete("google", AuthorizeParams(), Pat()));

    Http::Test::TestHttpClientPtr http;
    IdTokenVerifier verifier = MakeVerifier(provider, http);
    EXPECT_THROW(
        verifier.Verify(IdTokenFrom(provider.Token("google", TokenForm(code))),
                        ExpectationsFor("https://accounts.google.com")),
        IdTokenError);
}

TEST(StandInIdentityProviderTest, TheKeySetNamesOneRsaKey) {
    StandInIdentityProvider provider;
    Json::Value keys = Json::Value::FromText(provider.Keys().body);
    const Json::Value* list = nullptr;
    ASSERT_TRUE(keys.HasChild("keys", &list));
    ASSERT_NE(list->TryGetArray(), nullptr);
    ASSERT_EQ(list->TryGetArray()->size(), 1u);
    const Json::Value& key = (*list->TryGetArray())[0];
    EXPECT_EQ(key.Get<Json::JsonObject>().at("kty").Get<std::string>(), "RSA");
    EXPECT_EQ(key.Get<Json::JsonObject>().at("kid").Get<std::string>(), provider.Signer().KeyId());
}

TEST(StandInIdentityProviderTest, OnlyTheEnvironmentVariableTurnsItOn) {
    EnvironmentScope scope;
    EXPECT_FALSE(StandInSignInRequestedByEnvironment());
    EXPECT_EQ(MakeStandInIdentityProviderFromEnvironment(), nullptr);
    for (const char* on : { "1", "true", "TRUE" }) {
        SetStandInEnv(kStandInSignInEnvVar, on);
        EXPECT_TRUE(StandInSignInRequestedByEnvironment()) << on;
    }
    EXPECT_NE(MakeStandInIdentityProviderFromEnvironment(), nullptr);
    for (const char* off : { "0", "false", "yes", "" }) {
        SetStandInEnv(kStandInSignInEnvVar, off);
        EXPECT_FALSE(StandInSignInRequestedByEnvironment()) << off;
    }
}

TEST(JwtSignerTest, TwoSignersHaveDifferentKeysAndIds) {
    JwtSigner first;
    JwtSigner second;
    EXPECT_NE(first.KeyId(), second.KeyId());
    EXPECT_NE(first.KeySetJson(), second.KeySetJson());
    const std::string token = first.SignRs256("{}");
    EXPECT_EQ(std::count(token.begin(), token.end(), '.'), 2);
}

}  // namespace
}  // namespace Auth
