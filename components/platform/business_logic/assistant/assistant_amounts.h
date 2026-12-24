#pragma once

#include <cstdint>
#include <string>

namespace Assistant {

// Numbers as people read them in the assistant's messages.

// 100000 as "100,000".
std::string WithCommas(int64_t number);

// 123456 as "1,234.56 USD". Never negative.
std::string Usd(int64_t cents);

}  // namespace Assistant
