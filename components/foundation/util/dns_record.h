#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "util/json_value.h"

namespace Util {

// All the values a DNS name has of one type, as Route 53 and public DNS give them.
struct DnsRecordSet {
    std::string name;  // no trailing dot; "*.example.com" for a wildcard
    std::string type;  // "A", "AAAA", "CNAME", "MX", "TXT", "CAA", "NS", ...
    int64_t ttlSeconds = 300;
    // As they're written in a zone file: an MX is "10 mail.example.com.", and a TXT
    // has its quotes.
    std::vector<std::string> values;
    // Route 53 only: an alias of another AWS address, instead of values.
    std::string aliasDnsName;
    std::string aliasHostedZoneId;

    bool operator==(const DnsRecordSet&) const = default;
};

Json::Value JsonFromDnsRecord(const DnsRecordSet& record);
DnsRecordSet DnsRecordFromJson(const Json::Value& value);

// A TXT value as a zone file wants it: in quotes, in pieces of 255 characters at
// most. One that has its quotes already is left as it is.
std::string QuotedTxtValue(std::string_view text);

// Whether `value` is written as a zone file wants a value of `type`: "A", "AAAA",
// "CNAME", "MX", "TXT" (in its quotes), "CAA", "SRV" or "NS". False for other types.
bool IsDnsValue(std::string_view type, std::string_view value);

}  // namespace Util
