#include "leaked_password_checker_test_util.h"

#include <algorithm>

namespace Auth::Test {

bool StandInLeakedPasswordChecker::IsLeaked(std::string_view password) {
    asked.emplace_back(password);
    if (onAsked) {
        onAsked();
    }
    return std::find(leaked.begin(), leaked.end(), password) != leaked.end();
}

}  // namespace Auth::Test
