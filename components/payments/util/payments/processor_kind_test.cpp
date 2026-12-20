#include "processor_kind.h"

#include <gtest/gtest.h>

namespace Payments {
namespace {

TEST(ProcessorKindTest, NamesRoundTripThroughParse) {
    for (Processor processor : {Processor::Square, Processor::Stripe, Processor::PayPal, Processor::AuthorizeNet}) {
        EXPECT_EQ(ParseProcessor(ProcessorName(processor)), processor);
    }
    for (Mode mode : {Mode::Test, Mode::Live}) {
        EXPECT_EQ(ParseMode(ModeName(mode)), mode);
    }
}

TEST(ProcessorKindTest, StoredNamesAreFixed) {
    // These strings are in saved_cards rows and config_secrets; renaming one
    // would strand every card saved under it.
    EXPECT_EQ(ProcessorName(Processor::Square), "square");
    EXPECT_EQ(ProcessorName(Processor::Stripe), "stripe");
    EXPECT_EQ(ProcessorName(Processor::PayPal), "paypal");
    EXPECT_EQ(ProcessorName(Processor::AuthorizeNet), "authorize_net");
    EXPECT_EQ(ModeName(Mode::Test), "test");
    EXPECT_EQ(ModeName(Mode::Live), "live");
}

TEST(ProcessorKindTest, ParseRefusesAnythingElse) {
    EXPECT_FALSE(ParseProcessor("").has_value());
    EXPECT_FALSE(ParseProcessor("Square").has_value());
    EXPECT_FALSE(ParseProcessor("PayPal").has_value());
    EXPECT_FALSE(ParseProcessor("authorize.net").has_value());
    EXPECT_FALSE(ParseProcessor("Authorize_Net").has_value());
    EXPECT_FALSE(ParseMode("").has_value());
    EXPECT_FALSE(ParseMode("LIVE").has_value());
    EXPECT_FALSE(ParseMode("sandbox").has_value());
}

TEST(ProcessorKindTest, ProcessorModeComparesBothParts) {
    ProcessorMode stripeTest{Processor::Stripe, Mode::Test};
    EXPECT_TRUE(stripeTest == (ProcessorMode{Processor::Stripe, Mode::Test}));
    EXPECT_TRUE(stripeTest != (ProcessorMode{Processor::Stripe, Mode::Live}));
    EXPECT_TRUE(stripeTest != (ProcessorMode{Processor::Square, Mode::Test}));
    EXPECT_EQ(DescribeProcessorMode(stripeTest), "stripe/test");
}

}  // namespace
}  // namespace Payments
