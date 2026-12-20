#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace AuthorizeNet {

// Phase 26.2 (VAMP parity G19): Authorize.Net's JSON API reads a request's
// elements in the order its schema lists them, and refuses one that is out of
// order. Json::JsonObject keeps its keys sorted by name, so a request can't be
// built from one; this writes the object a field at a time, in the order the
// caller adds them.
class OrderedObject {
public:
    // "key":"value", the value escaped.
    OrderedObject& Add(std::string_view key, std::string_view value);
    // Added only when `value` is not empty.
    OrderedObject& AddIfPresent(std::string_view key, std::string_view value);
    // "key":"true" / "false": Authorize.Net takes its booleans as strings.
    OrderedObject& AddBool(std::string_view key, bool value);
    // "key":<object>, with the object's elements as it holds them.
    OrderedObject& AddObject(std::string_view key, const OrderedObject& value);
    // "key":[<object>, ...].
    OrderedObject& AddObjects(std::string_view key, const std::vector<OrderedObject>& values);

    bool Empty() const { return fields_.empty(); }

    // {"a":"1","b":{...}}
    std::string ToString() const;

private:
    // Each already written as `"key":value`.
    std::vector<std::string> fields_;
};

// The text as a JSON string, quotes included.
std::string JsonQuote(std::string_view text);

}  // namespace AuthorizeNet
