#include "business_logic/assistant/assistant_amounts.h"

#include <cstddef>

namespace Assistant {

std::string WithCommas(int64_t number) {
    std::string digits = std::to_string(number);
    for (int64_t at = static_cast<int64_t>(digits.size()) - 3; at > 0; at -= 3) {
        digits.insert(static_cast<std::size_t>(at), ",");
    }
    return digits;
}

std::string Usd(int64_t cents) {
    const std::string remainder = std::to_string(cents % 100);
    return WithCommas(cents / 100) + (remainder.size() < 2 ? ".0" : ".") + remainder + " USD";
}

}  // namespace Assistant
