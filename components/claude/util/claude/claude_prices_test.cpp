#include "util/claude/claude_prices.h"

#include <stdexcept>
#include <string>

#include <gtest/gtest.h>

namespace Claude {
namespace {

// The plan's worked call (Adding an AI Helpdesk, D3.2): 180 + 187.5 + 200
// millionths of a dollar.
TEST(ClaudePricesTest, TheWorkedCall) {
    Usage usage;
    usage.cacheReadTokens = 18000;
    usage.cacheWrite5mTokens = 1500;
    usage.outputTokens = 400;
    EXPECT_EQ(CostMicros(usage, kHaiku55Prices), 568);
}

TEST(ClaudePricesTest, EachKindOfTokenHasItsPrice) {
    const PriceTable prices{1000000, 2000000, 3000000, 4000000, 5000000};
    Usage usage;
    usage.inputTokens = 1;
    usage.outputTokens = 10;
    usage.cacheReadTokens = 100;
    usage.cacheWrite5mTokens = 1000;
    usage.cacheWrite1hTokens = 10000;
    EXPECT_EQ(CostMicros(usage, prices), 1 + 20 + 300 + 4000 + 50000);
    EXPECT_EQ(CostMicros(Usage{}, prices), 0);
}

TEST(ClaudePricesTest, ALongPromptCostsFiveTimesAsMuch) {
    Usage usage;
    usage.inputTokens = 20000;
    usage.cacheReadTokens = 70000;
    usage.cacheWrite1hTokens = 10000;
    usage.outputTokens = 1000;
    EXPECT_EQ(CostMicros(usage, kHaiku55Prices), 2000 + 700 + 2000 + 500);
    usage.cacheReadTokens += 100;  // now over 100,000, cached tokens included
    EXPECT_EQ(CostMicros(usage, kHaiku55Prices), (2000 + 701 + 2000 + 500) * 5);
}

TEST(ClaudePricesTest, OutputDoesNotMakeAPromptLong) {
    Usage usage;
    usage.inputTokens = 100000;
    usage.outputTokens = 100000;
    EXPECT_EQ(CostMicros(usage, kHaiku55Prices), 10000 + 50000);
}

TEST(ClaudePricesTest, UsOnlyPricesAreTenPercentMore) {
    EXPECT_EQ(kHaiku55UsPrices.input * 10, kHaiku55Prices.input * 11);
    EXPECT_EQ(kHaiku55UsPrices.output * 10, kHaiku55Prices.output * 11);
    EXPECT_EQ(kHaiku55UsPrices.cacheRead * 10, kHaiku55Prices.cacheRead * 11);
    EXPECT_EQ(kHaiku55UsPrices.cacheWrite5m * 10, kHaiku55Prices.cacheWrite5m * 11);
    EXPECT_EQ(kHaiku55UsPrices.cacheWrite1h * 10, kHaiku55Prices.cacheWrite1h * 11);
}

TEST(ClaudePricesTest, ParsesAnOverride) {
    EXPECT_EQ(ParsePrices("0.10,0.50,0.01,0.125,0.20"), kHaiku55Prices);
    EXPECT_EQ(ParsePrices(" 1, 5 ,0.1,1.25,2"), (PriceTable{1000000, 5000000, 100000, 1250000, 2000000}));
    EXPECT_EQ(ParsePrices("0,0,0,0,0.000001").cacheWrite1h, 1);
}

TEST(ClaudePricesTest, RefusesAMalformedOverride) {
    for (const std::string bad : {"", "1", "1,2,3,4", "1,2,3,4,5,6", "1,2,3,4,", "a,2,3,4,5",
             "-1,2,3,4,5", "1.,2,3,4,5", ".5,2,3,4,5", "0.0000001,2,3,4,5", "12345,2,3,4,5",
             "1.2.3,2,3,4,5", "$1,2,3,4,5"}) {
        try {
            ParsePrices(bad);
            ADD_FAILURE() << "took '" << bad << "'";
        } catch (const std::runtime_error& error) {
            EXPECT_NE(std::string(error.what()).find("HONUWARE_ASSISTANT_PRICES"),
                std::string::npos);
        }
    }
}

}  // namespace
}  // namespace Claude
