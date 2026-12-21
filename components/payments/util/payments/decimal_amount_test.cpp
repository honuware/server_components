#include "decimal_amount.h"

#include <gtest/gtest.h>

namespace Payments {
namespace {

TEST(DecimalAmountTest, FormatsMinorUnitsWithTwoDigits) {
    EXPECT_EQ(FormatDecimalAmount(2500), "25.00");
    EXPECT_EQ(FormatDecimalAmount(1999, "USD"), "19.99");
    EXPECT_EQ(FormatDecimalAmount(5), "0.05");
    EXPECT_EQ(FormatDecimalAmount(0), "0.00");
    EXPECT_EQ(FormatDecimalAmount(100000000), "1000000.00");
}

TEST(DecimalAmountTest, AWholeCurrencyHasNoPoint) {
    EXPECT_EQ(CurrencyDecimals("JPY"), 0);
    EXPECT_EQ(CurrencyDecimals("USD"), 2);
    EXPECT_EQ(FormatDecimalAmount(500, "JPY"), "500");
    EXPECT_EQ(ParseDecimalAmount("500", "JPY"), 500);
    EXPECT_FALSE(ParseDecimalAmount("500.00", "JPY").has_value());
}

TEST(DecimalAmountTest, ParsesWhatItFormats) {
    for (int64_t cents : {0, 1, 9, 10, 99, 100, 101, 2500, 123456789}) {
        EXPECT_EQ(ParseDecimalAmount(FormatDecimalAmount(cents)), cents) << cents;
    }
}

TEST(DecimalAmountTest, ParsesShorterFractionsAndWholeNumbers) {
    EXPECT_EQ(ParseDecimalAmount("25"), 2500);
    EXPECT_EQ(ParseDecimalAmount("25.5"), 2550);
    EXPECT_EQ(ParseDecimalAmount("0.07"), 7);
}

TEST(DecimalAmountTest, RefusesAnythingThatIsNotAPlainDecimal) {
    for (const char* bad : {"", ".5", "5.", "1.234", "-1.00", "1,00", "1e3", " 1.00", "1.0x", "abc",
                            "1.2.3", "9999999999999999.00"}) {
        EXPECT_FALSE(ParseDecimalAmount(bad).has_value()) << bad;
    }
}

TEST(DecimalAmountTest, ANegativeAmountKeepsItsSign) {
    EXPECT_EQ(FormatDecimalAmount(-250), "-2.50");
}

}  // namespace
}  // namespace Payments
