#include "processor_clients.h"

#include <gtest/gtest.h>

#include "processor_client_test_util.h"

namespace Payments {
namespace {

const ProcessorMode kSquareLive{Processor::Square, Mode::Live};
const ProcessorMode kStripeLive{Processor::Stripe, Mode::Live};
const ProcessorMode kStripeTest{Processor::Stripe, Mode::Test};

struct Studio {
    Test::TestProcessorClientPtr square = Test::MakeTestProcessorClient(Processor::Square);
    Test::TestProcessorClientPtr stripe = Test::MakeTestProcessorClient(Processor::Stripe);
    int made = 0;
    ProcessorClients clients;

    Studio()
        : clients([this](const ProcessorMode& pair) -> ProcessorClientPtr {
              ++made;
              if (pair == kSquareLive) return square;
              if (pair == kStripeLive) return stripe;
              return nullptr;
          }) {}
};

TEST(ProcessorClientsTest, ARenewalChargesTheProcessorThatHoldsTheCard) {
    Studio studio;
    // The studio has since switched to Stripe; this member's card is Square's.
    studio.clients.For(kStripeLive);

    PaymentResult result = ChargeSavedCard(
        studio.clients, {kSquareLive, "cust_sq", "ccof:sq1"}, 4900, "USD", "renewal-1", "Monthly");

    EXPECT_EQ(result.status, "COMPLETED");
    ASSERT_EQ(studio.square->GetCreatePaymentCalls().size(), 1u);
    EXPECT_TRUE(studio.stripe->GetCreatePaymentCalls().empty());
    const Payments::Test::CreatePaymentArgs& call = studio.square->GetCreatePaymentCalls()[0];
    EXPECT_EQ(call.sourceId, "ccof:sq1");
    EXPECT_EQ(call.customerId, "cust_sq");
    EXPECT_EQ(call.amountCents, 4900);
    EXPECT_EQ(call.idempotencyKey, "renewal-1");
    EXPECT_EQ(call.note, "Monthly");
    EXPECT_TRUE(call.offSession);
}

TEST(ProcessorClientsTest, AStripeCardIsChargedOnStripeEvenIfSquareIsCurrent) {
    Studio studio;
    ChargeSavedCard(studio.clients, {kStripeLive, "cus_1", "pm_1"}, 1000, "USD", "renewal-2");
    EXPECT_EQ(studio.stripe->GetCreatePaymentCalls().size(), 1u);
    EXPECT_TRUE(studio.square->GetCreatePaymentCalls().empty());
}

TEST(ProcessorClientsTest, ADeclinedRenewalIsTheSameDeclineOnEitherProcessor) {
    Studio studio;
    studio.square->QueuePaymentDeclined("CARD_DECLINED", "Declined");
    studio.stripe->QueuePaymentDeclined("generic_decline", "Declined");
    EXPECT_THROW(
        ChargeSavedCard(studio.clients, {kSquareLive, "c", "k"}, 100, "USD", "r1"),
        PaymentDeclinedException);
    EXPECT_THROW(
        ChargeSavedCard(studio.clients, {kStripeLive, "c", "k"}, 100, "USD", "r2"),
        PaymentDeclinedException);
}

TEST(ProcessorClientsTest, AClientIsMadeOncePerPair) {
    Studio studio;
    EXPECT_EQ(studio.clients.For(kSquareLive), studio.clients.For(kSquareLive));
    EXPECT_EQ(studio.made, 1);
    studio.clients.For(kStripeLive);
    EXPECT_EQ(studio.made, 2);
}

TEST(ProcessorClientsTest, ForgettingAPairMakesItAgain) {
    Studio studio;
    studio.clients.For(kSquareLive);
    studio.clients.Forget(kSquareLive);
    studio.clients.For(kSquareLive);
    EXPECT_EQ(studio.made, 2);
}

TEST(ProcessorClientsTest, ACardWhoseKeysWereRemovedIsNotChargedElsewhere) {
    Studio studio;
    try {
        ChargeSavedCard(studio.clients, {kStripeTest, "cus_1", "pm_1"}, 100, "USD", "r3");
        FAIL() << "expected a refusal";
    } catch (const InvalidRequestException& e) {
        EXPECT_EQ(e.GetCode(), "processor_not_configured");
    }
    EXPECT_TRUE(studio.square->GetCreatePaymentCalls().empty());
    EXPECT_TRUE(studio.stripe->GetCreatePaymentCalls().empty());
}

}  // namespace
}  // namespace Payments
