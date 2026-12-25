#include "dns_record.h"

#include "util/json_util.h"

namespace Util {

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
    constexpr size_t kLongestPiece = 255;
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

}  // namespace Util
