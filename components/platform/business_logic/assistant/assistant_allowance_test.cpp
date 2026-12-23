#include "business_logic/assistant/assistant_allowance.h"

#include <stdexcept>
#include <string>

#include <gtest/gtest.h>

#include "test/src/util/database_test_helper.h"
#include "util/secrets/secret_keys.h"

namespace Assistant {
namespace {

ExtraMonth Extra(int64_t messages, int64_t chargeMillicents) {
    ExtraMonth month;
    month.messages = messages;
    month.chargeMillicents = chargeMillicents;
    return month;
}

TEST(AssistantAllowanceTest, TheLimitBuysItsAmountDividedByThePriceRoundedDown) {
    const auto bought = [](int64_t limitCents, int64_t price) {
        return UseOfAllowance({ 2000, price, limitCents }, {}, 2000).extraLeft;
    };
    EXPECT_EQ(bought(2000, 400), 5000);
    EXPECT_EQ(bought(0, 400), 0);
    EXPECT_EQ(bought(1, 400), 2);     // 2.5
    EXPECT_EQ(bought(100, 700), 142);  // 142.86
    EXPECT_EQ(bought(1, 1001), 0) << "less than one message costs";
}

TEST(AssistantAllowanceTest, IncludedMessagesComeFirstAndExtraOnesAreNotCountedAgainstThem) {
    AllowanceUse use = UseOfAllowance({ 2000, 400, 2000 }, {}, 1500);
    EXPECT_EQ(use.includedUsed, 1500);
    EXPECT_EQ(use.includedLeft, 500);
    EXPECT_EQ(use.Left(), 5500);

    // 100 of them extra. A larger allowance from today is all still there to use.
    use = UseOfAllowance({ 3000, 400, 2000 }, Extra(100, 40'000), 2100);
    EXPECT_EQ(use.includedUsed, 2000);
    EXPECT_EQ(use.includedLeft, 1000);
    EXPECT_EQ(use.extraLeft, 4900);

    // A smaller one has nothing left, and charges for nothing already sent.
    use = UseOfAllowance({ 1000, 400, 2000 }, {}, 1500);
    EXPECT_EQ(use.includedLeft, 0);
    EXPECT_EQ(use.extraLeft, 5000);
}

TEST(AssistantAllowanceTest, APriceChangeLeavesWhatWasUsedAndBuysFewerOfTheRest) {
    // 1,000 messages at 4 USD; 16 USD of the 20 are left.
    const ExtraMonth month = Extra(1000, 400'000);
    EXPECT_EQ(UseOfAllowance({ 2000, 400, 2000 }, month, 3000).extraLeft, 4000);
    EXPECT_EQ(UseOfAllowance({ 2000, 800, 2000 }, month, 3000).extraLeft, 2000);
    EXPECT_EQ(month.ChargeCents(), 400);
    // A limit below the charge, however it came to be, buys nothing.
    EXPECT_EQ(UseOfAllowance({ 2000, 400, 100 }, month, 3000).extraLeft, 0);
}

TEST(AssistantAllowanceTest, TheSafetyNetIsACentForEveryMessageTheMonthCouldComeTo) {
    EXPECT_EQ(UseOfAllowance({ 2000, 400, 0 }, {}, 0).budgetCents, 2000);
    EXPECT_EQ(UseOfAllowance({ 2000, 400, 2000 }, {}, 0).budgetCents, 7000);
    EXPECT_EQ(UseOfAllowance({ 2000, 400, 2000 }, Extra(1000, 400'000), 3000).budgetCents, 7000)
        << "using them doesn't move it";
}

TEST(AssistantAllowanceTest, TheBillIsInWholeCentsRoundedDown) {
    EXPECT_EQ(Extra(2, 800).ChargeCents(), 0);
    EXPECT_EQ(Extra(3, 1200).ChargeCents(), 1);
}

TEST(AssistantAllowanceTest, EachMonthIsKept) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ExtraUsageKept", [&](Transaction& transaction) {
        const Secrets::SecretsHelperPtr secrets = Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper());
        EXPECT_EQ(ExtraUsage::Load(transaction, *secrets).Get(100).messages, 0);

        ExtraUsage usage;
        ExtraMonth month = Extra(7, 2800);
        month.includedAlert80 = 1;
        month.includedAlert100 = 2;
        month.limitAlert80Cents = 3;
        month.limitAlert100Cents = 4;
        usage.Set(100, month);
        usage.Set(200, Extra(1, 400));
        usage.Save(transaction, *secrets);

        const ExtraUsage loaded = ExtraUsage::Load(transaction, *secrets);
        EXPECT_EQ(loaded.Get(100).messages, 7);
        EXPECT_EQ(loaded.Get(100).chargeMillicents, 2800);
        EXPECT_EQ(loaded.Get(100).includedAlert80, 1);
        EXPECT_EQ(loaded.Get(100).includedAlert100, 2);
        EXPECT_EQ(loaded.Get(100).limitAlert80Cents, 3);
        EXPECT_EQ(loaded.Get(100).limitAlert100Cents, 4);
        EXPECT_EQ(loaded.Get(200).messages, 1);
        EXPECT_EQ(loaded.Get(300).messages, 0);
    });
}

TEST(AssistantAllowanceTest, WhatCantBeReadIsNeverTakenForNothingUsed) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ExtraUsageBad", [&](Transaction& transaction) {
        const Secrets::SecretsHelperPtr secrets = Secrets::MakeSecretsHelper(testDb.GetDatabaseHelper());
        for (const char* bad : { "{", "{}", "[{}]", "[{\"month_date_us\":100}]", "7" }) {
            secrets->AddSecret(transaction, Secrets::kAssistantExtraUsage, bad);
            EXPECT_THROW(ExtraUsage::Load(transaction, *secrets), std::runtime_error) << bad;
        }
    });
}

}  // namespace
}  // namespace Assistant
