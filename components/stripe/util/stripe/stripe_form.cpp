#include "stripe_form.h"

namespace Stripe {

std::string PercentEncode(std::string_view text, bool keepBrackets) {
    static const char* hex = "0123456789ABCDEF";
    std::string encoded;
    encoded.reserve(text.size());
    for (unsigned char character : text) {
        const bool unreserved = (character >= 'A' && character <= 'Z') ||
            (character >= 'a' && character <= 'z') ||
            (character >= '0' && character <= '9') ||
            character == '-' || character == '_' || character == '.' || character == '~';
        if (unreserved || (keepBrackets && (character == '[' || character == ']'))) {
            encoded.push_back(static_cast<char>(character));
        } else {
            encoded.push_back('%');
            encoded.push_back(hex[character >> 4]);
            encoded.push_back(hex[character & 0x0F]);
        }
    }
    return encoded;
}

FormBody& FormBody::Add(std::string_view name, std::string_view value) {
    fields_.emplace_back(std::string(name), std::string(value));
    return *this;
}

FormBody& FormBody::Add(std::string_view name, int64_t value) {
    return Add(name, std::to_string(value));
}

FormBody& FormBody::AddBool(std::string_view name, bool value) {
    return Add(name, value ? "true" : "false");
}

FormBody& FormBody::AddIfPresent(std::string_view name, std::string_view value) {
    if (!value.empty()) {
        Add(name, value);
    }
    return *this;
}

std::string FormBody::Encode() const {
    std::string body;
    for (const auto& [name, value] : fields_) {
        if (!body.empty()) body.push_back('&');
        body += PercentEncode(name, /*keepBrackets=*/true);
        body.push_back('=');
        body += PercentEncode(value);
    }
    return body;
}

}  // namespace Stripe
