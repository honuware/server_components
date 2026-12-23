#pragma once

#include <map>
#include <mutex>
#include <string>
#include <utility>

#include "util/http/http_client.h"
#include "util/payments/processor_client.h"

namespace PayPal {

// Keeps one PayPal client per studio and mode, so the access token a client
// holds is used until it runs out instead of being bought again for every
// request. When the studio's keys have changed since, the old client is
// dropped and a new one made. Thread-safe, and so are the clients.
class ClientCache {
public:
    ClientCache() = default;
    ClientCache(const ClientCache&) = delete;
    ClientCache& operator=(const ClientCache&) = delete;

    // `studio` is any name that is the studio's alone. `httpClient` is used
    // only when a client has to be made; null means a new one.
    Payments::ProcessorClientPtr Get(
        const std::string& studio,
        Payments::Mode mode,
        const std::string& clientId,
        const std::string& clientSecret,
        Http::HttpClientPtr httpClient);

private:
    struct Entry {
        std::string clientId;
        std::string clientSecret;
        Payments::ProcessorClientPtr client;
    };

    std::mutex mutex_;
    std::map<std::pair<std::string, Payments::Mode>, Entry> entries_;
};

}  // namespace PayPal
