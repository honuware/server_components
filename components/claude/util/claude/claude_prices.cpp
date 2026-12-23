#include "util/claude/claude_prices.h"

#include <array>
#include <stdexcept>
#include <string>

namespace Claude {

namespace {

constexpr int64_t kMicrosPerDollar = 1000000;

// "0.125" to 125000: up to four digits, then at most six decimals.
int64_t ParseDollars(std::string_view text) {
    const size_t point = text.find('.');
    const std::string_view whole = text.substr(0, point);
    const std::string_view decimals =
        point == std::string_view::npos ? std::string_view() : text.substr(point + 1);
    const bool decimalsMissing = point != std::string_view::npos && decimals.empty();
    if (whole.empty() || whole.size() > 4 || decimals.size() > 6 || decimalsMissing) {
        throw std::invalid_argument("not a price");
    }
    int64_t micros = 0;
    int64_t scale = kMicrosPerDollar;
    const auto digit = [](char c) -> int64_t {
        if (c < '0' || c > '9') throw std::invalid_argument("not a price");
        return c - '0';
    };
    for (char c : whole) micros = micros * 10 + digit(c) * kMicrosPerDollar;
    for (char c : decimals) micros += digit(c) * (scale /= 10);
    return micros;
}

std::string_view Trim(std::string_view text) {
    while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
    while (!text.empty() && text.back() == ' ') text.remove_suffix(1);
    return text;
}

}  // namespace

int64_t CostMicros(const Usage& usage, const PriceTable& prices) {
    int64_t total = usage.inputTokens * prices.input + usage.outputTokens * prices.output
        + usage.cacheReadTokens * prices.cacheRead
        + usage.cacheWrite5mTokens * prices.cacheWrite5m
        + usage.cacheWrite1hTokens * prices.cacheWrite1h;
    if (usage.PromptTokens() > kLongPromptTokens) total *= kLongPromptMultiplier;
    constexpr int64_t kTokensPerPrice = 1000000;
    return (total + kTokensPerPrice - 1) / kTokensPerPrice;
}

PriceTable ParsePrices(std::string_view text) {
    try {
        std::array<int64_t, 5> prices{};
        std::string_view rest = text;
        for (size_t i = 0; i < prices.size(); ++i) {
            const size_t comma = rest.find(',');
            const bool last = i + 1 == prices.size();
            if ((comma == std::string_view::npos) != last) {
                throw std::invalid_argument("not five prices");
            }
            prices[i] = ParseDollars(Trim(rest.substr(0, comma)));
            if (!last) rest.remove_prefix(comma + 1);
        }
        return {prices[0], prices[1], prices[2], prices[3], prices[4]};
    } catch (const std::invalid_argument&) {
        throw std::runtime_error(
            "HONUWARE_ASSISTANT_PRICES must be five prices in US dollars per million tokens "
            "(input, output, cache read, 5-minute cache write, 1-hour cache write), such as "
            "0.10,0.50,0.01,0.125,0.20, not '" + std::string(text) + "'");
    }
}

}  // namespace Claude
