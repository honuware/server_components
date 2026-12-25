#include "public_dns.h"

#include <stdexcept>
#include <utility>

#include "util/json_util.h"
#include "util/types.h"

namespace Util {
namespace {

constexpr long kTimeoutMilliseconds = 10000;
constexpr size_t kMaxResponseBytes = 1024 * 1024;

int TypeNumber(std::string_view type) {
    if (type == "A") return 1;
    if (type == "NS") return 2;
    if (type == "CNAME") return 5;
    if (type == "MX") return 15;
    if (type == "TXT") return 16;
    if (type == "AAAA") return 28;
    if (type == "CAA") return 257;
    throw std::invalid_argument("DNS type '" + std::string(type) + "' isn't one we look up");
}

std::string WithoutDot(std::string name) {
    if (!name.empty() && name.back() == '.') {
        name.pop_back();
    }
    return StringToLower(name);
}

int HexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// A CAA record may come as raw bytes, "\# 22 00 05 69 ...": a flags byte, the
// tag's length, the tag, and the value.
std::string CaaValue(const std::string& data) {
    if (data.rfind("\\#", 0) != 0) {
        return data;
    }
    const size_t afterLength = data.find(' ', 3);
    std::string bytes;
    int high = -1;
    for (size_t i = afterLength; i < data.size(); ++i) {
        const int digit = HexDigit(data[i]);
        if (digit < 0) continue;
        if (high < 0) {
            high = digit;
        } else {
            bytes += static_cast<char>(high * 16 + digit);
            high = -1;
        }
    }
    const size_t tagLength = bytes.size() < 2 ? 0 : static_cast<unsigned char>(bytes[1]);
    if (tagLength == 0 || bytes.size() < 2 + tagLength) {
        throw std::runtime_error("A CAA record couldn't be read");
    }
    return std::to_string(static_cast<unsigned char>(bytes[0])) + " " +
        bytes.substr(2, tagLength) + " " + QuotedTxtValue(bytes.substr(2 + tagLength));
}

class HttpPublicDns : public PublicDns {
public:
    explicit HttpPublicDns(Http::HttpClientPtr http) : http_(std::move(http)) {}

    std::optional<DnsRecordSet> Lookup(std::string_view name, std::string_view type) override {
        TypeNumber(type);
        Http::HttpRequest request;
        request.method = "GET";
        request.url = "https://cloudflare-dns.com/dns-query?name=" + URLEncodeQueryValue(name) +
            "&type=" + std::string(type);
        request.headers["accept"] = "application/dns-json";
        request.timeoutMilliseconds = kTimeoutMilliseconds;
        request.maxResponseBytes = kMaxResponseBytes;
        request.webOnly = true;
        const Http::HttpResponse response = http_->Execute(request);
        if (response.statusCode != 200) {
            throw std::runtime_error("The public DNS service answered " +
                std::to_string(response.statusCode) + " for " + std::string(name));
        }
        return ReadDnsAnswer(name, type, response.body);
    }

private:
    Http::HttpClientPtr http_;
};

}  // namespace

std::optional<DnsRecordSet> ReadDnsAnswer(
    std::string_view name, std::string_view type, std::string_view json) {
    constexpr int64_t kNoError = 0;
    constexpr int64_t kNoSuchName = 3;
    const Json::Value answer = Json::Value::FromText(json);
    const int64_t status = Json::IntMember(answer, "Status", -1);
    if (status != kNoError && status != kNoSuchName) {
        throw std::runtime_error("DNS couldn't answer for " + std::string(name) + " (status " +
            std::to_string(status) + ")");
    }
    DnsRecordSet record;
    record.name = std::string(name);
    record.type = std::string(type);
    const int wanted = TypeNumber(type);
    for (const Json::Value& item : Json::ArrayMember(answer, "Answer")) {
        // A name that's a CNAME brings its target's records along: they aren't its own.
        if (Json::IntMember(item, "type") != wanted ||
            WithoutDot(Json::TextMember(item, "name")) != WithoutDot(std::string(name))) {
            continue;
        }
        const std::string data = Json::TextMember(item, "data");
        if (type == "TXT") {
            record.values.push_back(QuotedTxtValue(data));
        } else if (type == "CAA") {
            record.values.push_back(CaaValue(data));
        } else {
            record.values.push_back(data);
        }
    }
    return record.values.empty() ? std::nullopt : std::optional(record);
}

PublicDnsPtr MakePublicDns(Http::HttpClientPtr http) {
    return std::make_shared<HttpPublicDns>(std::move(http));
}

}  // namespace Util
