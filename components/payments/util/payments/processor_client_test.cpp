#include "processor_client.h"

#include <stdexcept>

#include <gtest/gtest.h>

namespace Payments {
namespace {

TEST(ProcessorClientTest, ClassifiesEachFailureTheSameWhicheverProcessorRaisedIt) {
    EXPECT_EQ(ClassifyError(PaymentDeclinedException("card_declined", "no")), ErrorKind::Declined);
    EXPECT_EQ(ClassifyError(InvalidRequestException("bad", "no", "amount")), ErrorKind::InvalidRequest);
    EXPECT_EQ(ClassifyError(AuthenticationException("bad_key", "no")), ErrorKind::Authentication);
    EXPECT_EQ(ClassifyError(RateLimitException("slow down")), ErrorKind::Unavailable);
    EXPECT_EQ(ClassifyError(ServerException("api_error", "down")), ErrorKind::Unavailable);
    EXPECT_EQ(ClassifyError(NetworkException("no route")), ErrorKind::Unavailable);
    EXPECT_EQ(ClassifyError(std::runtime_error("something else")), ErrorKind::Unknown);
}

TEST(ProcessorClientTest, ExceptionsCarryTheirParts) {
    InvalidRequestException invalid("missing", "amount is required", "amount");
    EXPECT_EQ(invalid.GetField(), "amount");
    EXPECT_EQ(invalid.GetCode(), "missing");
    EXPECT_STREQ(invalid.what(), "amount is required");
    PaymentDeclinedException declined("insufficient_funds", "Not enough money");
    EXPECT_EQ(declined.GetCategory(), "PAYMENT_DECLINED");
    EXPECT_EQ(declined.GetDetail(), "Not enough money");
}

TEST(ProcessorClientTest, BackoffDoublesAndCaps) {
    RetryPolicy policy;
    policy.addJitter = false;
    policy.initialDelay = std::chrono::milliseconds(100);
    policy.maxDelay = std::chrono::milliseconds(350);
    policy.backoffMultiplier = 2.0;
    EXPECT_EQ(BackoffDelay(0, policy).count(), 100);
    EXPECT_EQ(BackoffDelay(1, policy).count(), 200);
    EXPECT_EQ(BackoffDelay(2, policy).count(), 350);
    EXPECT_EQ(BackoffDelay(9, policy).count(), 350);
}

TEST(ProcessorClientTest, BackoffJitterAddsAtMostTenPercent) {
    RetryPolicy policy;
    policy.initialDelay = std::chrono::milliseconds(1000);
    policy.maxDelay = std::chrono::milliseconds(1000);
    for (int i = 0; i < 50; ++i) {
        int64_t delay = BackoffDelay(0, policy).count();
        EXPECT_GE(delay, 1000);
        EXPECT_LE(delay, 1100);
    }
}

TEST(ProcessorClientTest, NoRetryPolicyHasNoRetries) {
    EXPECT_EQ(RetryPolicy::NoRetry().maxRetries, 0);
    EXPECT_GT(RetryPolicy::Default().maxRetries, 0);
}

// What the caller hears when `first` was thrown by one attempt and a rate limit
// ended the last.
ErrorKind KindAfterRateLimit(bool changesSomething, bool firstUnanswered, std::string* said) {
    UnansweredAttempt unanswered(changesSomething);
    if (firstUnanswered) {
        try {
            throw NetworkException("connection reset");
        } catch (const NetworkException&) {
            unanswered.Remember();
        }
    }
    try {
        try {
            throw RateLimitException("slow down");
        } catch (const RateLimitException&) {
            unanswered.Throw();
        }
    } catch (const std::exception& e) {
        *said = e.what();
        return ClassifyError(e);
    }
}

TEST(ProcessorClientTest, AnUnansweredAttemptIsThrownInPlaceOfALaterRefusal) {
    std::string said;
    EXPECT_EQ(KindAfterRateLimit(true, true, &said), ErrorKind::Unavailable);
    EXPECT_EQ(said, "connection reset");
}

TEST(ProcessorClientTest, WithNoUnansweredAttemptTheRefusalItselfIsThrown) {
    std::string said;
    EXPECT_EQ(KindAfterRateLimit(true, false, &said), ErrorKind::Unavailable);
    EXPECT_EQ(said, "slow down");
}

TEST(ProcessorClientTest, ALookupHasNoUnansweredAttemptToRemember) {
    std::string said;
    EXPECT_EQ(KindAfterRateLimit(false, true, &said), ErrorKind::Unavailable);
    EXPECT_EQ(said, "slow down");
}

}  // namespace
}  // namespace Payments
