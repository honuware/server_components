#include "business_logic/assistant/assistant_amounts.h"

#include <gtest/gtest.h>

namespace Assistant {
namespace {

TEST(AssistantAmountsTest, NumbersHaveCommasAndMoneyHasCents) {
    EXPECT_EQ(WithCommas(0), "0");
    EXPECT_EQ(WithCommas(999), "999");
    EXPECT_EQ(WithCommas(2000), "2,000");
    EXPECT_EQ(WithCommas(1234567), "1,234,567");
    EXPECT_EQ(Usd(0), "0.00 USD");
    EXPECT_EQ(Usd(5), "0.05 USD");
    EXPECT_EQ(Usd(1200), "12.00 USD");
    EXPECT_EQ(Usd(123456), "1,234.56 USD");
}

}  // namespace
}  // namespace Assistant
