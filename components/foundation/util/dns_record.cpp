#include "dns_record.h"

#include <algorithm>
#include <sstream>

#include "util/bind_address.h"
#include "util/domain_name.h"
#include "util/json_util.h"
#include "util/types.h"

namespace Util {
namespace {

constexpr size_t kLongestPiece = 255;  // of a TXT value
constexpr size_t kLongestTxt = 4000;   // Route 53's limit

// A host a record leads to. It may end in a dot, and have the underscores that
// "s1._domainkey.example.com" has.
bool IsTarget(std::string name) {
    if (!name.empty() && name.back() == '.') name.pop_back();
    std::replace(name.begin(), name.end(), '_', 'x');
    return IsDomainName(StringToLower(name));
}

bool IsNumberUpTo(const std::string& text, int most) {
    return !text.empty() && text.size() <= 5 &&
        text.find_first_not_of("0123456789") == std::string::npos && std::stoi(text) <= most;
}

// One or more pieces in quotes, with spaces between them.
bool IsQuotedText(std::string_view value) {
    if (value.size() > kLongestTxt) return false;
    size_t at = 0;
    while (true) {
        if (at >= value.size() || value[at] != '"') return false;
        size_t length = 0;
        for (++at; at < value.size() && value[at] != '"'; ++at, ++length) {
            if (value[at] < ' ' || value[at] > '~') return false;
            if (value[at] != '\\') continue;
            // "\"" is one character, and so is "\303", an octal code.
            const std::string_view code = value.substr(at + 1, 3);
            const bool isOctal = code.size() == 3 &&
                code.find_first_not_of("01234567") == std::string_view::npos;
            at += isOctal ? 3 : 1;
        }
        if (at >= value.size() || length > kLongestPiece) return false;
        if (++at == value.size()) return true;
        if (value[at] != ' ') return false;
        while (at < value.size() && value[at] == ' ') ++at;
    }
}

}  // namespace

Json::Value JsonFromDnsRecord(const DnsRecordSet& record) {
    Json::JsonObject object{
        {"name", record.name}, {"type", record.type}, {"ttl", record.ttlSeconds}};
    if (record.aliasDnsName.empty()) {
        object["values"] = Json::JsonFromStringArray(record.values);
    } else {
        object["alias"] = record.aliasDnsName;
        object["alias_zone"] = record.aliasHostedZoneId;
    }
    return Json::Value(object);
}

DnsRecordSet DnsRecordFromJson(const Json::Value& value) {
    DnsRecordSet record;
    record.name = Json::TextMember(value, "name");
    record.type = Json::TextMember(value, "type");
    record.ttlSeconds = Json::IntMember(value, "ttl", record.ttlSeconds);
    record.values = Json::TextArrayMember(value, "values");
    record.aliasDnsName = Json::TextMember(value, "alias");
    record.aliasHostedZoneId = Json::TextMember(value, "alias_zone");
    return record;
}

std::string QuotedTxtValue(std::string_view text) {
    if (text.size() >= 2 && text.front() == '"' && text.back() == '"') {
        return std::string(text);
    }
    std::string quoted = "\"";
    size_t inPiece = 0;
    for (char c : text) {
        if (inPiece == kLongestPiece) {
            quoted += "\" \"";
            inPiece = 0;
        }
        if (c == '"' || c == '\\') {
            quoted += '\\';
        }
        quoted += c;
        ++inPiece;
    }
    return quoted + "\"";
}

bool IsDnsValue(std::string_view type, std::string_view value) {
    const std::string text(value);
    if (type == "TXT") {
        return IsQuotedText(value);
    }
    if (type == "CAA") {
        const size_t tag = text.find(' ');
        const size_t quoted = tag == std::string::npos ? tag : text.find(' ', tag + 1);
        if (quoted == std::string::npos || quoted == tag + 1) return false;
        const std::string name = StringToLower(text.substr(tag + 1, quoted - tag - 1));
        return IsNumberUpTo(text.substr(0, tag), 255) &&
            name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789") ==
                std::string::npos &&
            IsQuotedText(value.substr(quoted + 1));
    }
    std::vector<std::string> parts;
    std::istringstream words(text);
    for (std::string word; words >> word;) parts.push_back(word);
    const size_t numbers = type == "MX" ? 1 : type == "SRV" ? 3 : 0;
    if (parts.size() != numbers + 1) {
        return false;
    }
    for (size_t i = 0; i < numbers; ++i) {
        if (!IsNumberUpTo(parts[i], 65535)) return false;
    }
    const std::string& last = parts.back();
    if (type == "A" || type == "AAAA") {
        const bool isIpv6 = last.find(':') != std::string::npos;
        return last == text && IsIpAddress(last) && isIpv6 == (type == "AAAA");
    }
    if (type == "MX" || type == "SRV") {
        return last == "." || IsTarget(last);  // "." says there's none
    }
    return (type == "CNAME" || type == "NS") && last == text && IsTarget(last);
}

}  // namespace Util
