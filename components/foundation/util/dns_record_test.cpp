#include "dns_record.h"

#include <string>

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

}  // namespace
}  // namespace Util
