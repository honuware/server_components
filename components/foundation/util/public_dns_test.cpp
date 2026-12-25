#include "public_dns.h"

#include <stdexcept>

#include <gtest/gtest.h>

#include "util/http/http_client_test_util.h"

namespace Util {
namespace {

TEST(PublicDnsTest, AsksForOneNameAndType) {
    const auto http = Http::Test::MakeTestHttpClient();
    http->QueueResponse(200, R"({"Status":0,"Answer":[
        {"name":"example.com","type":15,"TTL":300,"data":"10 mx1.example.net."},
        {"name":"example.com","type":15,"TTL":300,"data":"20 mx2.example.net."}]})");
    const auto found = MakePublicDns(http)->Lookup("example.com", "MX");
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->name, "example.com");
    EXPECT_EQ(found->type, "MX");
    EXPECT_EQ(found->values,
        (std::vector<std::string>{"10 mx1.example.net.", "20 mx2.example.net."}));
    ASSERT_EQ(http->GetRequestCount(), 1u);
    EXPECT_EQ(http->GetRequests()[0].url,
        "https://cloudflare-dns.com/dns-query?name=example.com&type=MX");
    EXPECT_EQ(http->GetRequests()[0].headers.at("accept"), "application/dns-json");
}

TEST(PublicDnsTest, NoRecordIsNotTheSameAsNoAnswer) {
    EXPECT_FALSE(ReadDnsAnswer("example.com", "A", R"({"Status":3})").has_value());
    EXPECT_FALSE(ReadDnsAnswer("example.com", "A", R"({"Status":0})").has_value());
    EXPECT_THROW(ReadDnsAnswer("example.com", "A", R"({"Status":2})"), std::runtime_error);
    EXPECT_THROW(ReadDnsAnswer("example.com", "A", "<html>"), std::runtime_error);

    const auto http = Http::Test::MakeTestHttpClient();
    http->QueueResponse(502, "");
    EXPECT_THROW(MakePublicDns(http)->Lookup("example.com", "A"), std::runtime_error);
    EXPECT_THROW(MakePublicDns(http)->Lookup("example.com", "LOC"), std::invalid_argument);
}

TEST(PublicDnsTest, LeavesOutWhatACnameLeadsTo) {
    const char* answer = R"({"Status":0,"Answer":[
        {"name":"www.example.com","type":5,"TTL":300,"data":"hosting.example.net."},
        {"name":"hosting.example.net","type":1,"TTL":300,"data":"192.0.2.7"}]})";
    EXPECT_FALSE(ReadDnsAnswer("www.example.com", "A", answer).has_value());
    ASSERT_TRUE(ReadDnsAnswer("www.example.com", "CNAME", answer).has_value());
}

TEST(PublicDnsTest, GivesTxtAndCaaAsAZoneFileWritesThem) {
    EXPECT_EQ(ReadDnsAnswer("example.com", "TXT",
        R"({"Status":0,"Answer":[{"name":"example.com","type":16,"data":"v=spf1 -all"}]})")
            ->values.at(0), "\"v=spf1 -all\"");
    EXPECT_EQ(ReadDnsAnswer("example.com", "CAA",
        R"({"Status":0,"Answer":[{"name":"example.com","type":257,"data":"0 issue \"amazon.com\""}]})")
            ->values.at(0), "0 issue \"amazon.com\"");
    // The same record as raw bytes.
    EXPECT_EQ(ReadDnsAnswer("example.com", "CAA",
        R"({"Status":0,"Answer":[{"name":"example.com","type":257,
            "data":"\\# 17 00 05 69 73 73 75 65 61 6d 61 7a 6f 6e 2e 63 6f 6d"}]})")
            ->values.at(0), "0 issue \"amazon.com\"");
    EXPECT_THROW(ReadDnsAnswer("example.com", "CAA",
        R"({"Status":0,"Answer":[{"name":"example.com","type":257,"data":"\\# 1 00"}]})"),
        std::runtime_error);
}

}  // namespace
}  // namespace Util
