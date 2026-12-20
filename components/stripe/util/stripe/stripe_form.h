#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Stripe {

// Stripe's API takes application/x-www-form-urlencoded bodies with nested
// fields spelled `metadata[order]=7` and lists `types[]=card`. FormBody builds
// one: fields stay in the order added, values are percent-encoded, and the
// brackets in a name are left as they are (Stripe reads either form).
class FormBody {
public:
    FormBody& Add(std::string_view name, std::string_view value);
    FormBody& Add(std::string_view name, int64_t value);
    FormBody& AddBool(std::string_view name, bool value);

    // Added only when `value` is not empty.
    FormBody& AddIfPresent(std::string_view name, std::string_view value);

    bool Empty() const { return fields_.empty(); }
    const std::vector<std::pair<std::string, std::string>>& Fields() const { return fields_; }

    // "a=1&b[c]=x%20y".
    std::string Encode() const;

private:
    std::vector<std::pair<std::string, std::string>> fields_;
};

// Percent-encodes everything but A-Z a-z 0-9 - _ . ~ (and, for a name, [ ]).
std::string PercentEncode(std::string_view text, bool keepBrackets = false);

}  // namespace Stripe
