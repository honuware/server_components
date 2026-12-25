#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "util/dns_record.h"
#include "util/http/http_client.h"

namespace Util {

// What anybody on the internet sees in a domain's DNS. DNS answers one name and
// one type at a time: it can't list what a domain has.
class PublicDns {
public:
    virtual ~PublicDns() = default;

    // The records `name` itself has of `type` ("A", "AAAA", "CNAME", "MX", "TXT",
    // "CAA" or "NS"); std::nullopt when it has none. Throws std::runtime_error when
    // nobody could say, which isn't the same as none.
    virtual std::optional<DnsRecordSet> Lookup(std::string_view name, std::string_view type) = 0;
};

using PublicDnsPtr = std::shared_ptr<PublicDns>;

// Asks Cloudflare's public resolver over HTTPS, so it needs no DNS library and
// answers the same on every machine.
// https://developers.cloudflare.com/1.1.1.1/encryption/dns-over-https/make-api-requests/dns-json/
PublicDnsPtr MakePublicDns(Http::HttpClientPtr http);

// The resolver's answer, read. Exposed so it's tested without a network.
std::optional<DnsRecordSet> ReadDnsAnswer(
    std::string_view name, std::string_view type, std::string_view json);

}  // namespace Util
