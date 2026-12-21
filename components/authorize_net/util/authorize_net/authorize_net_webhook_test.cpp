#include "authorize_net_webhook.h"

#include <gtest/gtest.h>

namespace AuthorizeNet {
namespace {

constexpr const char* kKey =
    "ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789"
    "ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789";
constexpr const char* kBody =
    R"({"notificationId":"b8e0e2f5","eventType":"net.authorize.payment.authcapture.created",
        "eventDate":"2026-12-20T10:00:00.000Z","webhookId":"w-1","payload":{"id":"2149186848","responseCode":1}})";

std::string Lower(std::string text) {
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

TEST(AuthorizeNetWebhookTest, AHeaderMadeWithTheKeyVerifies) {
    EXPECT_EQ(VerifyWebhookSignature(kBody, MakeSignatureHeader(kBody, kKey), kKey), WebhookVerdict::Valid);
}

TEST(AuthorizeNetWebhookTest, TheHeaderIsShaFiveTwelveAndUpperCaseHex) {
    const std::string header = MakeSignatureHeader(kBody, kKey);
    EXPECT_EQ(header.rfind("sha512=", 0), 0u);
    EXPECT_EQ(header.size(), 7u + 128u);
    for (size_t i = 7; i < header.size(); ++i) {
        EXPECT_TRUE(std::isdigit(static_cast<unsigned char>(header[i])) ||
                    (header[i] >= 'A' && header[i] <= 'F')) << header;
    }
}

TEST(AuthorizeNetWebhookTest, TheCaseOfTheHexAndOfThePrefixDoesNotMatter) {
    const std::string header = MakeSignatureHeader(kBody, kKey);
    EXPECT_EQ(VerifyWebhookSignature(kBody, Lower(header), kKey), WebhookVerdict::Valid);
    EXPECT_EQ(VerifyWebhookSignature(kBody, "SHA512=" + header.substr(7), kKey), WebhookVerdict::Valid);
}

TEST(AuthorizeNetWebhookTest, AKnownVector) {
    // RFC 4231 test case 2: key "Jefe", data "what do ya want for nothing?".
    EXPECT_EQ(
        MakeSignatureHeader("what do ya want for nothing?", "Jefe"),
        "sha512=164B7A7BFCF819E2E395FBE73B56E0A387BD64222E831FD610270CD7EA250554"
        "9758BF75C05A994A6D034F65F8F0E6FDCAEAB1A34D4A6B4B636E070A38BCE737");
}

TEST(AuthorizeNetWebhookTest, ATamperedBodyDoesNotVerify) {
    const std::string header = MakeSignatureHeader(kBody, kKey);
    EXPECT_EQ(VerifyWebhookSignature(std::string(kBody) + " ", header, kKey), WebhookVerdict::SignatureMismatch);
}

TEST(AuthorizeNetWebhookTest, AnotherKeysSignatureDoesNotVerify) {
    EXPECT_EQ(
        VerifyWebhookSignature(kBody, MakeSignatureHeader(kBody, "NOTTHESTUDIOSKEY"), kKey),
        WebhookVerdict::SignatureMismatch);
}

TEST(AuthorizeNetWebhookTest, NoKeyMeansNothingVerifies) {
    EXPECT_EQ(VerifyWebhookSignature(kBody, MakeSignatureHeader(kBody, ""), ""), WebhookVerdict::SignatureMismatch);
}

TEST(AuthorizeNetWebhookTest, NoHeaderOrAHeaderOfTheWrongShapeIsRefused) {
    EXPECT_EQ(VerifyWebhookSignature(kBody, "", kKey), WebhookVerdict::MissingHeader);
    EXPECT_EQ(VerifyWebhookSignature(kBody, "sha256=ABCD", kKey), WebhookVerdict::MalformedHeader);
    EXPECT_EQ(VerifyWebhookSignature(kBody, "sha512=", kKey), WebhookVerdict::MalformedHeader);
    EXPECT_EQ(VerifyWebhookSignature(kBody, "ABCD", kKey), WebhookVerdict::MalformedHeader);
}

TEST(AuthorizeNetWebhookTest, ATruncatedSignatureDoesNotVerify) {
    const std::string header = MakeSignatureHeader(kBody, kKey);
    EXPECT_EQ(VerifyWebhookSignature(kBody, header.substr(0, header.size() - 2), kKey), WebhookVerdict::SignatureMismatch);
}

TEST(AuthorizeNetWebhookTest, AKeyUsedAsItsHexBytesAlsoVerifies) {
    // Hex "00FF" is the two bytes 0x00 0xFF. A signature made with those bytes
    // (what a sender that decodes the key would produce) is accepted.
    const unsigned char bytes[2] = {0x00, 0xFF};
    const std::string asBytes(reinterpret_cast<const char*>(bytes), 2);
    const std::string header = MakeSignatureHeader(kBody, asBytes);
    EXPECT_EQ(VerifyWebhookSignature(kBody, header, "00FF"), WebhookVerdict::Valid);
    // And the text key still works.
    EXPECT_EQ(VerifyWebhookSignature(kBody, MakeSignatureHeader(kBody, "00FF"), "00FF"), WebhookVerdict::Valid);
    // A key that isn't hex has only the text reading.
    EXPECT_EQ(VerifyWebhookSignature(kBody, header, "00FG"), WebhookVerdict::SignatureMismatch);
}

TEST(AuthorizeNetWebhookTest, ParsesANotification) {
    auto event = ParseWebhookEvent(kBody);
    ASSERT_TRUE(event.has_value());
    EXPECT_EQ(event->notificationId, "b8e0e2f5");
    EXPECT_EQ(event->eventType, "net.authorize.payment.authcapture.created");
    EXPECT_EQ(event->eventDate, "2026-12-20T10:00:00.000Z");
    EXPECT_EQ(event->webhookId, "w-1");
    EXPECT_EQ(event->payload["id"].Get<std::string>(), "2149186848");
}

TEST(AuthorizeNetWebhookTest, ANotificationNeedsAnIdAndAType) {
    EXPECT_FALSE(ParseWebhookEvent(R"({"eventType": "x"})").has_value());
    EXPECT_FALSE(ParseWebhookEvent(R"({"notificationId": "x"})").has_value());
    EXPECT_FALSE(ParseWebhookEvent(R"({"notificationId": "", "eventType": "x"})").has_value());
    EXPECT_FALSE(ParseWebhookEvent("not json").has_value());
    EXPECT_FALSE(ParseWebhookEvent("").has_value());
}

}  // namespace
}  // namespace AuthorizeNet
