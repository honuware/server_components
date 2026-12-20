#include "business_logic/auth/id_token_verifier.h"

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include "business_logic/auth/stand_in_identity_provider.h"
#include "util/http/http_client_test_util.h"

// VAMP Phase 22.2. The tokens are signed with keys made in the test, and the
// provider's key set is served by a TestHttpClient.

namespace Auth {
namespace {

using ::testing::HasSubstr;

constexpr int64_t kNow = 1800000000;  // seconds since epoch, fixed for every test
constexpr const char* kAudience = "client-id-123";
constexpr const char* kIssuer = "https://accounts.google.com";
constexpr const char* kNonce = "nonce-abc";

Json::JsonObject GoodClaims() {
    Json::JsonObject claims;
    claims["iss"] = Json::Value(kIssuer);
    claims["aud"] = Json::Value(kAudience);
    claims["sub"] = Json::Value("subject-1");
    claims["email"] = Json::Value("pat@example.com");
    claims["email_verified"] = Json::Value(true);
    claims["given_name"] = Json::Value("Pat");
    claims["family_name"] = Json::Value("Lee");
    claims["nonce"] = Json::Value(kNonce);
    claims["iat"] = Json::Value(kNow - 10);
    claims["exp"] = Json::Value(kNow + 3000);
    return claims;
}

std::string Payload(const Json::JsonObject& claims) {
    return Json::Value(claims).ToString();
}

IdTokenExpectations Expectations() {
    IdTokenExpectations expectations;
    expectations.audience = kAudience;
    expectations.issuer = kIssuer;
    expectations.nonce = kNonce;
    expectations.nowSeconds = kNow;
    return expectations;
}

// What a test needs: a signer whose keys the "provider" serves, and a verifier
// reading them through the test client. `fetches` counts the key-set requests.
struct Provider {
    JwtSigner signer;
    Http::Test::TestHttpClientPtr http = Http::Test::MakeTestHttpClient();
    int64_t clockUs = kNow * 1000000LL;
    int fetches = 0;
    std::unique_ptr<IdTokenVerifier> verifier;

    Provider() {
        http->SetResponseHandler([this](const Http::HttpRequest&) {
            ++fetches;
            Http::HttpResponse response;
            response.statusCode = 200;
            response.body = signer.KeySetJson();
            return response;
        });
        verifier = std::make_unique<IdTokenVerifier>(
            http, "https://keys.example/keys", [this]() { return clockUs; });
    }
};

std::string ErrorOf(Provider& provider, const std::string& token,
                    const IdTokenExpectations& expectations = Expectations()) {
    try {
        provider.verifier->Verify(token, expectations);
    } catch (const IdTokenError& error) {
        return error.what();
    }
    return "";
}

TEST(IdTokenVerifierTest, AGoodTokenIsAccepted) {
    Provider provider;
    VerifiedIdToken verified = provider.verifier->Verify(
        provider.signer.SignRs256(Payload(GoodClaims())), Expectations());
    EXPECT_EQ(verified.subject, "subject-1");
    EXPECT_EQ(verified.email, "pat@example.com");
    EXPECT_TRUE(verified.emailVerified);
    EXPECT_EQ(verified.givenName, "Pat");
    EXPECT_EQ(verified.familyName, "Lee");
    EXPECT_EQ(verified.issuer, kIssuer);
}

TEST(IdTokenVerifierTest, AudienceMayBeAnArrayThatNamesUs) {
    Provider provider;
    Json::JsonObject claims = GoodClaims();
    claims["aud"] = Json::Value(Json::JsonArray{ Json::Value("other"), Json::Value(kAudience) });
    EXPECT_EQ(ErrorOf(provider, provider.signer.SignRs256(Payload(claims))), "");
}

TEST(IdTokenVerifierTest, ATokenSignedByTheWrongKeyIsRefused) {
    Provider provider;
    JwtSigner stranger;
    // The header names the provider's key id, but a different key signed it.
    Json::JsonObject header;
    header["alg"] = Json::Value("RS256");
    header["kid"] = Json::Value(provider.signer.KeyId());
    const std::string forged =
        stranger.Sign(Json::Value(header).ToString(), Payload(GoodClaims()));
    EXPECT_THAT(ErrorOf(provider, forged), HasSubstr("signature"));
}

TEST(IdTokenVerifierTest, ATokenWhoseKeyIsNotPublishedIsRefused) {
    Provider provider;
    JwtSigner stranger;
    EXPECT_THAT(ErrorOf(provider, stranger.SignRs256(Payload(GoodClaims()))),
                HasSubstr("key"));
}

TEST(IdTokenVerifierTest, AnAlgorithmOfNoneIsRefused) {
    Provider provider;
    Json::JsonObject header;
    header["alg"] = Json::Value("none");
    header["kid"] = Json::Value(provider.signer.KeyId());
    const std::string unsigned_token =
        Base64UrlEncode(Json::Value(header).ToString()) + "." +
        Base64UrlEncode(Payload(GoodClaims())) + ".";
    EXPECT_THAT(ErrorOf(provider, unsigned_token), HasSubstr("RS256"));
    // Even with a signature part bolted on.
    EXPECT_THAT(ErrorOf(provider, unsigned_token + "AAAA"), HasSubstr("RS256"));
}

TEST(IdTokenVerifierTest, AnyOtherAlgorithmIsRefusedBeforeTheSignatureIsChecked) {
    Provider provider;
    for (const char* algorithm : { "HS256", "RS384", "ES256", "rs256", "" }) {
        Json::JsonObject header;
        header["alg"] = Json::Value(algorithm);
        header["kid"] = Json::Value(provider.signer.KeyId());
        const std::string token = provider.signer.Sign(
            Json::Value(header).ToString(), Payload(GoodClaims()));
        EXPECT_THAT(ErrorOf(provider, token), HasSubstr("RS256")) << algorithm;
    }
    EXPECT_EQ(provider.fetches, 0) << "refused before any key was fetched";
}

TEST(IdTokenVerifierTest, ATamperedPayloadIsRefused) {
    Provider provider;
    const std::string good = provider.signer.SignRs256(Payload(GoodClaims()));
    Json::JsonObject claims = GoodClaims();
    claims["sub"] = Json::Value("someone-else");
    const size_t firstDot = good.find('.');
    const size_t secondDot = good.find('.', firstDot + 1);
    const std::string tampered = good.substr(0, firstDot + 1) +
        Base64UrlEncode(Payload(claims)) + good.substr(secondDot);
    EXPECT_THAT(ErrorOf(provider, tampered), HasSubstr("signature"));
}

TEST(IdTokenVerifierTest, TheWrongAudienceIsRefused) {
    Provider provider;
    Json::JsonObject claims = GoodClaims();
    claims["aud"] = Json::Value("someone-elses-client");
    EXPECT_THAT(ErrorOf(provider, provider.signer.SignRs256(Payload(claims))),
                HasSubstr("audience"));
}

TEST(IdTokenVerifierTest, AMissingAudienceIsRefused) {
    Provider provider;
    Json::JsonObject claims = GoodClaims();
    claims.erase("aud");
    EXPECT_THAT(ErrorOf(provider, provider.signer.SignRs256(Payload(claims))),
                HasSubstr("audience"));
}

TEST(IdTokenVerifierTest, TheWrongIssuerIsRefused) {
    Provider provider;
    Json::JsonObject claims = GoodClaims();
    claims["iss"] = Json::Value("https://evil.example.com");
    EXPECT_THAT(ErrorOf(provider, provider.signer.SignRs256(Payload(claims))),
                HasSubstr("issuer"));
}

TEST(IdTokenVerifierTest, AnAlternateIssuerTheProviderAlsoUsesIsAccepted) {
    Provider provider;
    IdTokenExpectations expectations = Expectations();
    expectations.alternateIssuers = { "accounts.google.com" };
    Json::JsonObject claims = GoodClaims();
    claims["iss"] = Json::Value("accounts.google.com");
    EXPECT_NO_THROW(provider.verifier->Verify(
        provider.signer.SignRs256(Payload(claims)), expectations));

    // Only the ones listed, exactly.
    claims["iss"] = Json::Value("accounts.google.com.evil.example");
    EXPECT_THROW(provider.verifier->Verify(
        provider.signer.SignRs256(Payload(claims)), expectations), IdTokenError);
    // And without the list, the form without a scheme is refused.
    claims["iss"] = Json::Value("accounts.google.com");
    EXPECT_THAT(ErrorOf(provider, provider.signer.SignRs256(Payload(claims))),
                HasSubstr("issuer"));
}

TEST(IdTokenVerifierTest, AnOldExpiryIsRefused) {
    Provider provider;
    Json::JsonObject claims = GoodClaims();
    claims["exp"] = Json::Value(kNow - 3600);
    EXPECT_THAT(ErrorOf(provider, provider.signer.SignRs256(Payload(claims))),
                HasSubstr("expired"));
}

TEST(IdTokenVerifierTest, TwoMinutesOfClockDriftAreAllowedButNotMore) {
    Provider provider;
    Json::JsonObject claims = GoodClaims();
    claims["exp"] = Json::Value(kNow - 119);
    EXPECT_EQ(ErrorOf(provider, provider.signer.SignRs256(Payload(claims))), "");
    claims["exp"] = Json::Value(kNow - 121);
    EXPECT_THAT(ErrorOf(provider, provider.signer.SignRs256(Payload(claims))),
                HasSubstr("expired"));
}

TEST(IdTokenVerifierTest, AMissingExpiryIsRefused) {
    Provider provider;
    Json::JsonObject claims = GoodClaims();
    claims.erase("exp");
    EXPECT_THAT(ErrorOf(provider, provider.signer.SignRs256(Payload(claims))),
                HasSubstr("expiry"));
}

TEST(IdTokenVerifierTest, ATokenIssuedInTheFutureIsRefused) {
    Provider provider;
    Json::JsonObject claims = GoodClaims();
    claims["iat"] = Json::Value(kNow + 600);
    EXPECT_THAT(ErrorOf(provider, provider.signer.SignRs256(Payload(claims))),
                HasSubstr("future"));
}

TEST(IdTokenVerifierTest, TheWrongNonceIsRefused) {
    Provider provider;
    Json::JsonObject claims = GoodClaims();
    claims["nonce"] = Json::Value("another-sign-ins-nonce");
    EXPECT_THAT(ErrorOf(provider, provider.signer.SignRs256(Payload(claims))),
                HasSubstr("nonce"));
}

TEST(IdTokenVerifierTest, AMissingNonceIsRefused) {
    Provider provider;
    Json::JsonObject claims = GoodClaims();
    claims.erase("nonce");
    EXPECT_THAT(ErrorOf(provider, provider.signer.SignRs256(Payload(claims))),
                HasSubstr("nonce"));
}

TEST(IdTokenVerifierTest, ATokenWithNoSubjectIsRefused) {
    Provider provider;
    Json::JsonObject claims = GoodClaims();
    claims.erase("sub");
    EXPECT_THAT(ErrorOf(provider, provider.signer.SignRs256(Payload(claims))),
                HasSubstr("subject"));
}

constexpr const char* kTenant = "9188040d-6c67-4c5b-b112-36a304b66dad";

IdTokenExpectations MicrosoftExpectations() {
    IdTokenExpectations expectations = Expectations();
    expectations.issuer = "https://login.microsoftonline.com/{tid}/v2.0";
    return expectations;
}

Json::JsonObject MicrosoftClaims() {
    Json::JsonObject claims = GoodClaims();
    claims["iss"] = Json::Value(std::string("https://login.microsoftonline.com/") + kTenant + "/v2.0");
    claims["tid"] = Json::Value(kTenant);
    claims["oid"] = Json::Value("object-1");
    claims.erase("email_verified");
    return claims;
}

TEST(IdTokenVerifierTest, MicrosoftsIssuerHoldsTheTokensOwnTenant) {
    Provider provider;
    VerifiedIdToken verified = provider.verifier->Verify(
        provider.signer.SignRs256(Payload(MicrosoftClaims())), MicrosoftExpectations());
    EXPECT_EQ(verified.tenantId, kTenant);
    EXPECT_EQ(verified.objectId, "object-1");
    EXPECT_FALSE(verified.emailVerified);
}

TEST(IdTokenVerifierTest, AMicrosoftIssuerThatDoesNotMatchItsTenantIsRefused) {
    Provider provider;
    Json::JsonObject claims = MicrosoftClaims();
    // Issued by one tenant, claiming to be from another.
    claims["tid"] = Json::Value("11111111-2222-3333-4444-555555555555");
    EXPECT_THAT(
        ErrorOf(provider, provider.signer.SignRs256(Payload(claims)), MicrosoftExpectations()),
        HasSubstr("issuer"));
}

TEST(IdTokenVerifierTest, AMicrosoftTokenWithNoTenantOrANonGuidTenantIsRefused) {
    Provider provider;
    Json::JsonObject claims = MicrosoftClaims();
    claims.erase("tid");
    EXPECT_THAT(
        ErrorOf(provider, provider.signer.SignRs256(Payload(claims)), MicrosoftExpectations()),
        HasSubstr("tenant"));
    claims["tid"] = Json::Value("../../evil");
    claims["iss"] = Json::Value("https://login.microsoftonline.com/../../evil/v2.0");
    EXPECT_THAT(
        ErrorOf(provider, provider.signer.SignRs256(Payload(claims)), MicrosoftExpectations()),
        HasSubstr("tenant"));
}

TEST(IdTokenVerifierTest, TheKeysAreFetchedOnceAndCached) {
    Provider provider;
    for (int i = 0; i < 3; ++i) {
        provider.verifier->Verify(
            provider.signer.SignRs256(Payload(GoodClaims())), Expectations());
    }
    EXPECT_EQ(provider.fetches, 1);
}

TEST(IdTokenVerifierTest, TheKeyFetchHasATimeoutAndASizeLimit) {
    Provider provider;
    provider.verifier->Verify(
        provider.signer.SignRs256(Payload(GoodClaims())), Expectations());
    ASSERT_EQ(provider.http->GetRequestCount(), 1u);
    const Http::HttpRequest& request = provider.http->GetRequests()[0];
    EXPECT_EQ(request.url, "https://keys.example/keys");
    EXPECT_EQ(request.method, "GET");
    EXPECT_GT(request.timeoutMilliseconds, 0);
    EXPECT_GT(request.maxResponseBytes, 0u);
}

TEST(IdTokenVerifierTest, ANewKeyIdTriggersOneRefetchButNotMoreThanOneAMinute) {
    Provider provider;
    provider.verifier->Verify(
        provider.signer.SignRs256(Payload(GoodClaims())), Expectations());
    ASSERT_EQ(provider.fetches, 1);

    JwtSigner unknown;
    // Right away: the cached keys were fetched a moment ago, so no new fetch.
    provider.clockUs += 10 * 1000000LL;
    EXPECT_THAT(ErrorOf(provider, unknown.SignRs256(Payload(GoodClaims()))), HasSubstr("key"));
    EXPECT_EQ(provider.fetches, 1) << "10 seconds after the last fetch";

    // A minute on, an unknown key id is worth one look.
    provider.clockUs += 60 * 1000000LL;
    EXPECT_THAT(ErrorOf(provider, unknown.SignRs256(Payload(GoodClaims()))), HasSubstr("key"));
    EXPECT_EQ(provider.fetches, 2);

    // And again within the minute: refused without a request.
    EXPECT_THAT(ErrorOf(provider, unknown.SignRs256(Payload(GoodClaims()))), HasSubstr("key"));
    EXPECT_EQ(provider.fetches, 2);
}

TEST(IdTokenVerifierTest, ARotatedKeyIsPickedUpByTheRefetch) {
    Provider provider;
    provider.verifier->Verify(
        provider.signer.SignRs256(Payload(GoodClaims())), Expectations());

    // The provider rotates: a new key is published in place of the old one.
    auto rotated = std::make_shared<JwtSigner>();
    provider.http->SetResponseHandler([&provider, rotated](const Http::HttpRequest&) {
        ++provider.fetches;
        Http::HttpResponse response;
        response.statusCode = 200;
        response.body = rotated->KeySetJson();
        return response;
    });
    provider.clockUs += 120 * 1000000LL;
    EXPECT_EQ(ErrorOf(provider, rotated->SignRs256(Payload(GoodClaims()))), "");
    EXPECT_EQ(provider.fetches, 2);
    // The key it replaced no longer verifies anything.
    EXPECT_THAT(ErrorOf(provider, provider.signer.SignRs256(Payload(GoodClaims()))),
                HasSubstr("key"));
}

TEST(IdTokenVerifierTest, ACachedKeyIsNotTrustedForMoreThanADay) {
    Provider provider;
    provider.verifier->Verify(
        provider.signer.SignRs256(Payload(GoodClaims())), Expectations());
    provider.clockUs += (24 * 60 * 60 + 1) * 1000000LL;
    provider.verifier->Verify(
        provider.signer.SignRs256(Payload(GoodClaims())), Expectations());
    EXPECT_EQ(provider.fetches, 2);
}

TEST(IdTokenVerifierTest, AFailedKeyFetchIsAnIdTokenError) {
    Provider provider;
    provider.http->SetResponseHandler([](const Http::HttpRequest&) {
        Http::HttpResponse response;
        response.statusCode = 500;
        return response;
    });
    EXPECT_THAT(ErrorOf(provider, provider.signer.SignRs256(Payload(GoodClaims()))),
                HasSubstr("500"));

    provider.http->ClearResponseHandler();
    provider.http->QueueError("connection refused");
    provider.clockUs += 120 * 1000000LL;
    EXPECT_THAT(ErrorOf(provider, provider.signer.SignRs256(Payload(GoodClaims()))),
                HasSubstr("could not be fetched"));
}

TEST(IdTokenVerifierTest, MalformedTokensAreRefused) {
    Provider provider;
    for (const char* token : {
             "", "abc", "a.b", "a.b.c.d", "!!!.???.***",
             "e30.e30.", "e30.e30.AAAA" }) {
        EXPECT_NE(ErrorOf(provider, token), "") << token;
    }
    EXPECT_NE(ErrorOf(provider, std::string(20000, 'a')), "");
    // A header that decodes to something that isn't JSON.
    const std::string notJson = Base64UrlEncode("not json") + "." +
        Base64UrlEncode("{}") + ".AAAA";
    EXPECT_NE(ErrorOf(provider, notJson), "");
}

TEST(Base64UrlTest, RoundTripsAndRejectsWhatIsNotBase64Url) {
    for (const std::string text : { std::string(""), std::string("a"), std::string("ab"),
                                    std::string("abc"), std::string("\xff\xfe\x00\x01", 4) }) {
        std::string decoded;
        ASSERT_TRUE(Base64UrlDecode(Base64UrlEncode(text), decoded)) << text.size();
        EXPECT_EQ(decoded, text);
    }
    std::string ignored;
    EXPECT_FALSE(Base64UrlDecode("ab=", ignored)) << "padding";
    EXPECT_FALSE(Base64UrlDecode("a+b/", ignored)) << "the standard alphabet";
    EXPECT_FALSE(Base64UrlDecode("a", ignored)) << "a length no input makes";
    EXPECT_FALSE(Base64UrlDecode("ab cd", ignored));
}

}  // namespace
}  // namespace Auth
