#pragma once

#include <cstddef>
#include <string_view>

namespace Auth {

// Whether this is one of the 10,000 most common passwords of 8 characters or
// more. Give it in lower case. Shorter ones are the length rule's job.
bool IsCommonPassword(std::string_view lowerCasePassword);

// The list itself, in byte order, for its test.
std::size_t CommonPasswordCount();
std::string_view CommonPasswordAt(std::size_t index);

}  // namespace Auth
