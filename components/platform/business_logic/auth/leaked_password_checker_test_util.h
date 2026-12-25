#pragma once

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "business_logic/auth/leaked_password_checker.h"

namespace Auth::Test {

// Stands in for Pwned Passwords: says "leaked" for the passwords it was given,
// and remembers what it was asked.
class StandInLeakedPasswordChecker : public LeakedPasswordChecker {
public:
    bool IsLeaked(std::string_view password) override;

    std::vector<std::string> leaked;
    std::vector<std::string> asked;
    // Called at each question, before it is answered.
    std::function<void()> onAsked;
};

using StandInLeakedPasswordCheckerPtr = std::shared_ptr<StandInLeakedPasswordChecker>;

}  // namespace Auth::Test
