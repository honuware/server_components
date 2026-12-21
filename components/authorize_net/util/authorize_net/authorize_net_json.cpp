#include "authorize_net_json.h"

namespace AuthorizeNet {

std::string JsonQuote(std::string_view text) {
    static const char* hex = "0123456789abcdef";
    std::string quoted = "\"";
    for (unsigned char character : text) {
        switch (character) {
            case '"': quoted += "\\\""; break;
            case '\\': quoted += "\\\\"; break;
            case '\n': quoted += "\\n"; break;
            case '\r': quoted += "\\r"; break;
            case '\t': quoted += "\\t"; break;
            default:
                if (character < 0x20) {
                    quoted += "\\u00";
                    quoted.push_back(hex[character >> 4]);
                    quoted.push_back(hex[character & 0x0F]);
                } else {
                    quoted.push_back(static_cast<char>(character));
                }
        }
    }
    quoted.push_back('"');
    return quoted;
}

OrderedObject& OrderedObject::Add(std::string_view key, std::string_view value) {
    fields_.push_back(JsonQuote(key) + ":" + JsonQuote(value));
    return *this;
}

OrderedObject& OrderedObject::AddIfPresent(std::string_view key, std::string_view value) {
    if (!value.empty()) Add(key, value);
    return *this;
}

OrderedObject& OrderedObject::AddBool(std::string_view key, bool value) {
    return Add(key, value ? "true" : "false");
}

OrderedObject& OrderedObject::AddObject(std::string_view key, const OrderedObject& value) {
    fields_.push_back(JsonQuote(key) + ":" + value.ToString());
    return *this;
}

OrderedObject& OrderedObject::AddObjects(std::string_view key, const std::vector<OrderedObject>& values) {
    std::string array = "[";
    for (size_t i = 0; i < values.size(); ++i) {
        if (i > 0) array.push_back(',');
        array += values[i].ToString();
    }
    array.push_back(']');
    fields_.push_back(JsonQuote(key) + ":" + array);
    return *this;
}

std::string OrderedObject::ToString() const {
    std::string text = "{";
    for (size_t i = 0; i < fields_.size(); ++i) {
        if (i > 0) text.push_back(',');
        text += fields_[i];
    }
    text.push_back('}');
    return text;
}

}  // namespace AuthorizeNet
