#include "stripe_webhook.h"

#include <gtest/gtest.h>

namespace Stripe {
namespace {

constexpr int64_t kNow = 1'800'000'000;
const std::string kSecret = "whsec_test_secret_value";
const std::string kBody = R"({"id":"evt_1","type":"payment_intent.succeeded","livemode":false,
    "created":1799999990,"data":{"object":{"id":"pi_1","amount":2500,"status":"succeeded"}}})";

TEST(StripeWebhookTest, ASignatureWeMadeVerifies) {
    std::string header = MakeSignatureHeader(kBody, kSecret, kNow);
    EXPECT_EQ(VerifyWebhookSignature(kBody, header, kSecret, kNow), WebhookVerdict::Valid);
}

TEST(StripeWebhookTest, TheSignatureIsHmacSha256OfTimestampDotBody) {
    // The expected value was computed independently (Python's hmac module) for
    // the signed text "1700000000.{}" keyed by "secret".
    EXPECT_EQ(MakeSignatureHeader("{}", "secret", 1'700'000'000),
        "t=1700000000,v1=b8569b78799ff9e3cbff0fc2d63a33a2b57f3282abd07c37ae5e8e7d79a5f163");
}

TEST(StripeWebhookTest, ATamperedBodyIsRefused) {
    std::string header = MakeSignatureHeader(kBody, kSecret, kNow);
    std::string tampered = kBody;
    tampered.replace(tampered.find("2500"), 4, "9999");
    EXPECT_EQ(VerifyWebhookSignature(tampered, header, kSecret, kNow), WebhookVerdict::SignatureMismatch);
}

TEST(StripeWebhookTest, TheWrongSecretIsRefused) {
    std::string header = MakeSignatureHeader(kBody, kSecret, kNow);
    EXPECT_EQ(VerifyWebhookSignature(kBody, header, "whsec_other", kNow), WebhookVerdict::SignatureMismatch);
}

TEST(StripeWebhookTest, AnEmptySecretNeverVerifiesAnything) {
    std::string header = MakeSignatureHeader(kBody, "", kNow);
    EXPECT_EQ(VerifyWebhookSignature(kBody, header, "", kNow), WebhookVerdict::SignatureMismatch);
}

TEST(StripeWebhookTest, ACapturedRequestCannotBeReplayedLater) {
    std::string header = MakeSignatureHeader(kBody, kSecret, kNow);
    EXPECT_EQ(VerifyWebhookSignature(kBody, header, kSecret, kNow + 301),
        WebhookVerdict::TimestampOutsideTolerance);
    EXPECT_EQ(VerifyWebhookSignature(kBody, header, kSecret, kNow + 300), WebhookVerdict::Valid);
    // A timestamp from the future is as suspect as one from the past.
    EXPECT_EQ(VerifyWebhookSignature(kBody, header, kSecret, kNow - 301),
        WebhookVerdict::TimestampOutsideTolerance);
}

TEST(StripeWebhookTest, ToleranceCanBeChanged) {
    std::string header = MakeSignatureHeader(kBody, kSecret, kNow);
    EXPECT_EQ(VerifyWebhookSignature(kBody, header, kSecret, kNow + 60, 30),
        WebhookVerdict::TimestampOutsideTolerance);
}

TEST(StripeWebhookTest, ANewTimestampWithAnOldSignatureIsRefused) {
    std::string header = MakeSignatureHeader(kBody, kSecret, kNow - 10'000);
    std::string forged = "t=" + std::to_string(kNow) + header.substr(header.find(",v1="));
    EXPECT_EQ(VerifyWebhookSignature(kBody, forged, kSecret, kNow), WebhookVerdict::SignatureMismatch);
}

TEST(StripeWebhookTest, AnyOfSeveralV1SignaturesMayMatch) {
    std::string good = MakeSignatureHeader(kBody, kSecret, kNow);
    std::string header = "t=" + std::to_string(kNow) + ",v1=" + std::string(64, '0') + "," +
        good.substr(good.find("v1=")) + ",v0=ignored";
    EXPECT_EQ(VerifyWebhookSignature(kBody, header, kSecret, kNow), WebhookVerdict::Valid);
}

TEST(StripeWebhookTest, MissingAndMalformedHeadersAreTold) {
    EXPECT_EQ(VerifyWebhookSignature(kBody, "", kSecret, kNow), WebhookVerdict::MissingHeader);
    EXPECT_EQ(VerifyWebhookSignature(kBody, "garbage", kSecret, kNow), WebhookVerdict::MalformedHeader);
    EXPECT_EQ(VerifyWebhookSignature(kBody, "v1=abc", kSecret, kNow), WebhookVerdict::MalformedHeader);
    EXPECT_EQ(VerifyWebhookSignature(kBody, "t=123", kSecret, kNow), WebhookVerdict::MalformedHeader);
    EXPECT_EQ(VerifyWebhookSignature(kBody, "t=abc,v1=def", kSecret, kNow), WebhookVerdict::MalformedHeader);
}

TEST(StripeWebhookTest, ASignatureOfTheWrongLengthIsRefusedNotCrashed) {
    std::string header = "t=" + std::to_string(kNow) + ",v1=abcd";
    EXPECT_EQ(VerifyWebhookSignature(kBody, header, kSecret, kNow), WebhookVerdict::SignatureMismatch);
}

TEST(StripeWebhookTest, ParsesAnEvent) {
    auto event = ParseWebhookEvent(kBody);
    ASSERT_TRUE(event.has_value());
    EXPECT_EQ(event->id, "evt_1");
    EXPECT_EQ(event->type, "payment_intent.succeeded");
    EXPECT_FALSE(event->livemode);
    EXPECT_EQ(event->createdSeconds, 1799999990);
    EXPECT_EQ(event->object["id"].Get<std::string>(), "pi_1");
}

TEST(StripeWebhookTest, ALiveEventSaysSo) {
    auto event = ParseWebhookEvent(R"({"id":"evt_2","type":"charge.refunded","livemode":true})");
    ASSERT_TRUE(event.has_value());
    EXPECT_TRUE(event->livemode);
}

TEST(StripeWebhookTest, SomethingThatIsNotAnEventIsRefused) {
    EXPECT_FALSE(ParseWebhookEvent("not json").has_value());
    EXPECT_FALSE(ParseWebhookEvent("{}").has_value());
    EXPECT_FALSE(ParseWebhookEvent(R"({"id":"evt_1"})").has_value());
    EXPECT_FALSE(ParseWebhookEvent(R"({"id":"","type":"x"})").has_value());
    EXPECT_FALSE(ParseWebhookEvent("[1,2]").has_value());
}

}  // namespace
}  // namespace Stripe
