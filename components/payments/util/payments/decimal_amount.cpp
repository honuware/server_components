#include "decimal_amount.h"

namespace Payments {

int CurrencyDecimals(std::string_view currency) {
    if (currency == "JPY" || currency == "HUF" || currency == "TWD") return 0;
    return 2;
}

std::string FormatDecimalAmount(int64_t minorUnits, std::string_view currency) {
    const int decimals = CurrencyDecimals(currency);
    const bool negative = minorUnits < 0;
    // Negated in unsigned arithmetic so the most negative value stays defined.
    uint64_t magnitude = negative ? (~static_cast<uint64_t>(minorUnits) + 1)
                                  : static_cast<uint64_t>(minorUnits);
    std::string digits = std::to_string(magnitude);
    if (decimals > 0) {
        while (digits.size() <= static_cast<size_t>(decimals)) digits.insert(digits.begin(), '0');
        digits.insert(digits.size() - decimals, ".");
    }
    return negative ? "-" + digits : digits;
}

std::optional<int64_t> ParseDecimalAmount(std::string_view text, std::string_view currency) {
    const size_t decimals = static_cast<size_t>(CurrencyDecimals(currency));
    if (text.empty()) return std::nullopt;

    size_t point = text.find('.');
    std::string_view whole = text.substr(0, point);
    std::string_view fraction =
        point == std::string_view::npos ? std::string_view() : text.substr(point + 1);
    if (whole.empty() || whole.size() > 15) return std::nullopt;
    if (point != std::string_view::npos && (decimals == 0 || fraction.empty())) return std::nullopt;
    if (fraction.size() > decimals) return std::nullopt;

    int64_t total = 0;
    for (char c : whole) {
        if (c < '0' || c > '9') return std::nullopt;
        total = total * 10 + (c - '0');
    }
    for (size_t i = 0; i < decimals; ++i) {
        int digit = 0;
        if (i < fraction.size()) {
            if (fraction[i] < '0' || fraction[i] > '9') return std::nullopt;
            digit = fraction[i] - '0';
        }
        total = total * 10 + digit;
    }
    return total;
}

}  // namespace Payments
