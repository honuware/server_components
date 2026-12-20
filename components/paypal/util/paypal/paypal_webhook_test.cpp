#include "paypal_webhook.h"

#include <gtest/gtest.h>

namespace PayPal {
namespace {

TEST(PayPalWebhookTest, ReadsTheFieldsWeActOn) {
    auto event = ParseWebhookEvent(R"({
        "id": "WH-1", "event_type": "PAYMENT.CAPTURE.COMPLETED", "resource_type": "capture",
        "create_time": "2026-12-20T10:00:00.000Z",
        "resource": {"id": "CAP-9", "status": "COMPLETED"}
    })");
    ASSERT_TRUE(event.has_value());
    EXPECT_EQ(event->id, "WH-1");
    EXPECT_EQ(event->eventType, "PAYMENT.CAPTURE.COMPLETED");
    EXPECT_EQ(event->resourceType, "capture");
    EXPECT_EQ(event->createTime, "2026-12-20T10:00:00.000Z");
    EXPECT_EQ(event->resource["id"].Get<std::string>(), "CAP-9");
}

TEST(PayPalWebhookTest, AnEventNeedsAnIdAndAType) {
    EXPECT_FALSE(ParseWebhookEvent(R"({"event_type": "X"})").has_value());
    EXPECT_FALSE(ParseWebhookEvent(R"({"id": "WH-1"})").has_value());
    EXPECT_FALSE(ParseWebhookEvent(R"({"id": "", "event_type": "X"})").has_value());
    EXPECT_FALSE(ParseWebhookEvent(R"({"id": 7, "event_type": "X"})").has_value());
}

TEST(PayPalWebhookTest, SomethingThatIsNotJsonIsNotAnEvent) {
    EXPECT_FALSE(ParseWebhookEvent("").has_value());
    EXPECT_FALSE(ParseWebhookEvent("not json").has_value());
    EXPECT_FALSE(ParseWebhookEvent("[1, 2]").has_value());
}

TEST(PayPalWebhookTest, AMissingResourceIsAnEmptyOne) {
    auto event = ParseWebhookEvent(R"({"id": "WH-2", "event_type": "VAULT.PAYMENT-TOKEN.DELETED"})");
    ASSERT_TRUE(event.has_value());
    EXPECT_EQ(event->resourceType, "");
    EXPECT_FALSE(event->resource.HasChildren());
}

TEST(PayPalWebhookTest, ACertAddressMustBePayPalsOwn) {
    EXPECT_TRUE(IsPayPalCertUrl("https://api.paypal.com/v1/notifications/certs/CERT-360caa42"));
    EXPECT_TRUE(IsPayPalCertUrl("https://api.sandbox.paypal.com/v1/notifications/certs/CERT-1"));
    EXPECT_TRUE(IsPayPalCertUrl("https://paypal.com/certs/1"));
}

TEST(PayPalWebhookTest, AnythingElseIsNotACertAddress) {
    for (const char* bad : {
             "", "http://api.paypal.com/certs/1", "https://evil.example/certs/1",
             "https://paypal.com.evil.example/certs/1", "https://notpaypal.com/certs/1",
             "https://api.paypal.com@evil.example/certs/1", "https://api.paypal.com:8443/certs/1",
             "https://evil.example\\.paypal.com/certs", "https://", "https:///certs/1",
             "ftp://api.paypal.com/certs/1"}) {
        EXPECT_FALSE(IsPayPalCertUrl(bad)) << bad;
    }
}

}  // namespace
}  // namespace PayPal
