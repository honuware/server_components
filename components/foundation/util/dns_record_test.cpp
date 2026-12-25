#include "dns_record.h"

#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace Util {
namespace {

TEST(DnsRecordTest, GoesThroughJsonUnchanged) {
    DnsRecordSet mail;
    mail.name = "example.com";
    mail.type = "MX";
    mail.ttlSeconds = 3600;
    mail.values = {"10 mx1.example.net.", "20 mx2.example.net."};
    EXPECT_EQ(DnsRecordFromJson(JsonFromDnsRecord(mail)), mail);

    DnsRecordSet alias;
    alias.name = "www.example.com";
    alias.type = "A";
    alias.aliasDnsName = "d111111abcdef8.cloudfront.net";
    alias.aliasHostedZoneId = "ZONE";
    EXPECT_EQ(DnsRecordFromJson(JsonFromDnsRecord(alias)), alias);

    EXPECT_EQ(DnsRecordFromJson(Json::Value("nonsense")), DnsRecordSet{});
}

TEST(DnsRecordTest, QuotesATxtValueOnce) {
    EXPECT_EQ(QuotedTxtValue("v=spf1 -all"), "\"v=spf1 -all\"");
    EXPECT_EQ(QuotedTxtValue("\"v=spf1 -all\""), "\"v=spf1 -all\"");
    EXPECT_EQ(QuotedTxtValue("\"a\" \"b\""), "\"a\" \"b\"");
    EXPECT_EQ(QuotedTxtValue("a\"b"), "\"a\\\"b\"");
    EXPECT_EQ(QuotedTxtValue(std::string(300, 'k')),
        "\"" + std::string(255, 'k') + "\" \"" + std::string(45, 'k') + "\"");
}

TEST(DnsRecordTest, KnowsHowEachTypesValueIsWritten) {
    const std::vector<std::pair<std::string, std::string>> right = {
        {"A", "192.0.2.1"}, {"AAAA", "2001:db8::1"}, {"CNAME", "mail.host.example."},
        {"CNAME", "s1._domainkey.host.example"}, {"NS", "ns1.host.example."},
        {"MX", "10 mail.host.example."}, {"MX", "0 ."}, {"SRV", "0 5 5060 sip.host.example."},
        {"CAA", "0 issue \"amazon.com\""}, {"CAA", "0 issue \";\""},
        {"TXT", "\"v=spf1 -all\""}, {"TXT", "\"a\" \"b\""}, {"TXT", "\"a\\\"b\""},
        {"TXT", "\"\\303\\251\""}, {"TXT", QuotedTxtValue("x" + std::string(300, '"'))}};
    for (const auto& [type, value] : right) {
        EXPECT_TRUE(IsDnsValue(type, value)) << type << " " << value;
    }
    const std::vector<std::pair<std::string, std::string>> wrong = {
        {"A", ""}, {"A", "192.0.2"}, {"A", "2001:db8::1"}, {"A", "192.0.2.1 "},
        {"AAAA", "192.0.2.1"}, {"CNAME", "a b"}, {"CNAME", "https://host.example/"},
        {"CNAME", "."}, {"MX", "mail.host.example."}, {"MX", "10"}, {"MX", "70000 mail.example"},
        {"MX", "10 mail.example. x"}, {"SRV", "0 5 sip.host.example."}, {"CAA", "0 issue"},
        {"CAA", "0 issue amazon.com"}, {"CAA", "issue \"amazon.com\""},
        {"TXT", "v=spf1 -all"}, {"TXT", "\"a\"b\""}, {"TXT", "\"a\\\""},
        {"TXT", "\"" + std::string(256, 'k') + "\""}, {"TXT", "\"caf\xc3\xa9\""},
        {"TXT", QuotedTxtValue(std::string(4000, 'k'))}, {"SOA", "x"}};
    for (const auto& [type, value] : wrong) {
        EXPECT_FALSE(IsDnsValue(type, value)) << type << " " << value;
    }
}

}  // namespace
}  // namespace Util
