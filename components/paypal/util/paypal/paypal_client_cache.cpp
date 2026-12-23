#include "paypal_client_cache.h"

#include "paypal_client.h"

namespace PayPal {

Payments::ProcessorClientPtr ClientCache::Get(
    const std::string& studio,
    Payments::Mode mode,
    const std::string& clientId,
    const std::string& clientSecret,
    Http::HttpClientPtr httpClient) {
    std::lock_guard<std::mutex> lock(mutex_);
    Entry& entry = entries_[{studio, mode}];
    if (entry.client == nullptr || entry.clientId != clientId ||
        entry.clientSecret != clientSecret) {
        if (httpClient == nullptr) {
            httpClient = Http::MakeHttpClient();
        }
        entry.client = MakePayPalClient(std::move(httpClient), clientId, clientSecret, mode);
        entry.clientId = clientId;
        entry.clientSecret = clientSecret;
    }
    return entry.client;
}

}  // namespace PayPal
