#pragma once

#include <cstdint>
#include <map>

#include "business_logic/assistant/assistant_settings.h"
#include "sql_util/database_access/transaction.h"
#include "util/secrets/secrets_helper.h"

namespace Assistant {

// Helpdesk Phase 11: what a studio's plan includes, and the messages beyond it
// (D7.3). The arithmetic, and where a month's extra messages are kept;
// AssistantLimits is what decides and counts, under the studio's lock.

// A thousandth of a US cent. A price in cents per 1,000 messages is the same
// number of these per message, so nothing here is ever rounded.
inline constexpr int64_t kMillicentsPerCent = 1'000;

// One month's messages beyond the allowance. The charge is added up a message at
// a time, each at the price of its moment, so a new price can't change what the
// earlier ones cost.
struct ExtraMonth {
    int64_t messages = 0;
    int64_t chargeMillicents = 0;
    // The allowance (in messages) or limit (in cents) each alert was last sent
    // for; 0 when it hasn't been sent this month. As for the budget's alerts, a
    // raised one warns again.
    int64_t includedAlert80 = 0;
    int64_t includedAlert100 = 0;
    int64_t limitAlert80Cents = 0;
    int64_t limitAlert100Cents = 0;

    // What to put on the studio's bill, in whole cents: never more than its limit.
    int64_t ChargeCents() const { return chargeMillicents / kMillicentsPerCent; }
};

// Every month's, by the month's date token. Kept as one config_secrets row
// (Secrets::kAssistantExtraUsage), beside the settings it's counted against, and
// for good: it's what the studio was billed by. Only change it holding the
// limits' lock.
class ExtraUsage {
public:
    // Throws when what is stored can't be read. Taking it for nothing used would
    // let the month be charged a second time.
    static ExtraUsage Load(Transaction& transaction, const Secrets::SecretsHelper& secrets);
    void Save(Transaction& transaction, Secrets::SecretsHelper& secrets) const;

    // A month with nothing extra is all zeros.
    ExtraMonth Get(int64_t monthDateUs) const;
    void Set(int64_t monthDateUs, const ExtraMonth& month) { months_[monthDateUs] = month; }

private:
    std::map<int64_t, ExtraMonth> months_;
};

// Where a month stands against the allowance.
struct AllowanceUse {
    int64_t includedUsed = 0;
    int64_t includedLeft = 0;
    // How many more the charge limit buys at today's price.
    int64_t extraLeft = 0;
    // The safety net the studio never sees: a cent, about three times the
    // average, for every message the month could come to.
    int64_t budgetCents = 0;

    int64_t Left() const { return includedLeft + extraLeft; }
};

// `messages` are all the month's, the extra ones included.
AllowanceUse UseOfAllowance(
    const AllowanceSettings& settings, const ExtraMonth& month, int64_t messages);

}  // namespace Assistant
