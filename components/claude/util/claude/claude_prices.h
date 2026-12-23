#pragma once

#include <cstdint>
#include <string_view>

#include "util/claude/claude_messages.h"

namespace Claude {

// What a million tokens of each kind cost, in millionths of a US dollar: 100000
// is 0.10 USD. Whole numbers, so a month of calls adds up exactly.
struct PriceTable {
    int64_t input = 0;
    int64_t output = 0;
    int64_t cacheRead = 0;
    int64_t cacheWrite5m = 0;
    int64_t cacheWrite1h = 0;

    bool operator==(const PriceTable&) const = default;
};

// Claude Haiku 5.5, for prompts of up to 100,000 tokens (read 12/22/2026). A
// request processed only in the US through Bedrock's us endpoint costs 10 percent
// more.
constexpr PriceTable kHaiku55Prices{100000, 500000, 10000, 125000, 200000};
constexpr PriceTable kHaiku55UsPrices{110000, 550000, 11000, 137500, 220000};

// Past this many prompt tokens (cached ones included), every token of the
// request costs five times as much.
constexpr int64_t kLongPromptTokens = 100000;
constexpr int64_t kLongPromptMultiplier = 5;

// What one response cost, in millionths of a US dollar, rounded up.
int64_t CostMicros(const Usage& usage, const PriceTable& prices);

// HONUWARE_ASSISTANT_PRICES: US dollars per million tokens of input, output,
// cache read, 5-minute cache write and 1-hour cache write, such as
// "0.10,0.50,0.01,0.125,0.20". Throws std::runtime_error for anything else.
PriceTable ParsePrices(std::string_view text);

}  // namespace Claude
