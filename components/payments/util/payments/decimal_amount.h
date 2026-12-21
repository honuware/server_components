#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace Payments {

// Phase 26 (VAMP parity G19): the app speaks integer minor units ("cents");
// PayPal and Authorize.Net speak decimal strings ("25.00"). These two turn one
// into the other without a floating-point number anywhere, so 1999 cents is
// "19.99" and never "19.990000000000002".

// How many digits follow the point for an ISO 4217 code (upper case): 0 for the
// currencies PayPal takes whole (JPY, HUF, TWD), 2 for the rest.
int CurrencyDecimals(std::string_view currency);

// 2500, "USD" -> "25.00"; 500, "JPY" -> "500".
std::string FormatDecimalAmount(int64_t minorUnits, std::string_view currency = "USD");

// "25.00" -> 2500. Empty when the text isn't a plain non-negative decimal with
// at most the currency's digits after the point.
std::optional<int64_t> ParseDecimalAmount(std::string_view text, std::string_view currency = "USD");

}  // namespace Payments
