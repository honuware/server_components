#include "http_client.h"

#include <curl/curl.h>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <stdexcept>

#ifdef _WIN32
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#endif

namespace Http {

namespace {

// What the write and pre-request callbacks need from the request, and what
// they report back to Execute.
struct TransferState {
    std::string body;
    size_t maxResponseBytes = 0;
    bool tooLarge = false;
    std::string refusedAddress;
};

size_t WriteCallback(void* contents, size_t size, size_t nmemb, TransferState* state) {
    size_t totalSize = size * nmemb;
    if (state->maxResponseBytes > 0 &&
        state->body.size() + totalSize > state->maxResponseBytes) {
        // Anything other than totalSize makes curl stop with CURLE_WRITE_ERROR.
        state->tooLarge = true;
        return 0;
    }
    state->body.append(static_cast<char*>(contents), totalSize);
    return totalSize;
}

// CURLOPT_PREREQFUNCTION: runs once the connection is up and before the request
// goes out, with the address actually connected to.
int CheckConnectedAddress(void* clientp, char* connectedAddress, char* /*localAddress*/,
                          int /*connectedPort*/, int /*localPort*/) {
    auto* state = static_cast<TransferState*>(clientp);
    if (connectedAddress == nullptr || !IsPublicInternetAddress(connectedAddress)) {
        state->refusedAddress = connectedAddress == nullptr ? "(unknown)" : connectedAddress;
        return CURL_PREREQFUNC_ABORT;
    }
    return CURL_PREREQFUNC_OK;
}

bool IsPublicIPv4(const std::array<uint8_t, 4>& a) {
    if (a[0] == 0) return false;                                  // 0.0.0.0/8 ("this host")
    if (a[0] == 10) return false;                                 // 10/8
    if (a[0] == 100 && (a[1] & 0xC0) == 64) return false;         // 100.64/10 carrier-grade NAT
    if (a[0] == 127) return false;                                // 127/8 loopback
    if (a[0] == 169 && a[1] == 254) return false;                 // 169.254/16 link-local + metadata
    if (a[0] == 172 && (a[1] & 0xF0) == 16) return false;         // 172.16/12
    if (a[0] == 192 && a[1] == 0 && a[2] == 0) return false;      // 192.0.0/24 IETF protocol
    if (a[0] == 192 && a[1] == 168) return false;                 // 192.168/16
    if (a[0] == 198 && (a[1] & 0xFE) == 18) return false;         // 198.18/15 benchmarking
    if (a[0] >= 224) return false;                                // 224/4 multicast, 240/4 reserved
    return true;
}

size_t HeaderCallback(char* buffer, size_t size, size_t nitems,
                      HttpResponse* response) {
    size_t totalSize = size * nitems;
    ParseResponseHeaderLine(std::string_view(buffer, totalSize), *response);
    return totalSize;
}

bool IsSetCookie(std::string_view name) {
    constexpr std::string_view kSetCookie = "set-cookie";
    if (name.size() != kSetCookie.size()) return false;
    for (size_t i = 0; i < name.size(); ++i) {
        const char c = name[i];
        const char lower = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
        if (lower != kSetCookie[i]) return false;
    }
    return true;
}

class HttpClientImpl : public HttpClient {
public:
    HttpClientImpl() = default;
    ~HttpClientImpl() override = default;

    HttpResponse Execute(const HttpRequest& request) override {
        CURL* curl = curl_easy_init();
        if (!curl) {
            throw std::runtime_error("Failed to initialize CURL");
        }

        HttpResponse response;
        TransferState state;
        state.maxResponseBytes = request.maxResponseBytes;

        curl_easy_setopt(curl, CURLOPT_URL, request.url.c_str());
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteCallback);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &state);
        curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, HeaderCallback);
        curl_easy_setopt(curl, CURLOPT_HEADERDATA, &response);

        // Set method and body
        if (request.method == "POST") {
            curl_easy_setopt(curl, CURLOPT_POST, 1L);
            curl_easy_setopt(curl, CURLOPT_POSTFIELDS, request.body.c_str());
            curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE,
                             static_cast<long>(request.body.size()));
        } else if (request.method == "PUT") {
            curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "PUT");
            curl_easy_setopt(curl, CURLOPT_POSTFIELDS, request.body.c_str());
            curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE,
                             static_cast<long>(request.body.size()));
        } else if (request.method == "DELETE") {
            curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "DELETE");
        } else if (request.method == "PATCH") {
            curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "PATCH");
            curl_easy_setopt(curl, CURLOPT_POSTFIELDS, request.body.c_str());
            curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE,
                             static_cast<long>(request.body.size()));
        }
        // GET is default, no special handling needed

        if (request.timeoutMilliseconds > 0) {
            curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, request.timeoutMilliseconds);
        }
        if (request.connectTimeoutMilliseconds > 0) {
            curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, request.connectTimeoutMilliseconds);
        }
        if (request.timeoutMilliseconds > 0 || request.connectTimeoutMilliseconds > 0) {
            // libcurl's timeouts use signals unless told not to, which is unsafe
            // in a threaded server.
            curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        }
        if (request.maxResponseBytes > 0) {
            // Stops a body whose Content-Length is already too big before any
            // of it is read; the write callback catches the rest (no length,
            // or a compressed body that decodes larger).
            curl_easy_setopt(curl, CURLOPT_MAXFILESIZE_LARGE,
                             static_cast<curl_off_t>(request.maxResponseBytes));
        }
        if (request.acceptCompressed) {
            // "" = every encoding this libcurl was built to decode.
            curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
        }
        if (request.webOnly) {
            curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
            curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
            curl_easy_setopt(curl, CURLOPT_PREREQFUNCTION, CheckConnectedAddress);
            curl_easy_setopt(curl, CURLOPT_PREREQDATA, &state);
        }
        // Set explicitly rather than left to curl's default: a caller fetching
        // someone else's URL re-checks each hop itself (H14).
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);

        // SSL certificate verification
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);

        const char* caBundle = std::getenv("CURL_CA_BUNDLE");
        if (caBundle) {
            curl_easy_setopt(curl, CURLOPT_CAINFO, caBundle);
        } else {
            curl_easy_setopt(curl, CURLOPT_CAINFO, "certs/cacert.pem");
        }

        // Set headers
        struct curl_slist* headers = nullptr;
        for (const auto& [key, value] : request.headers) {
            std::string header = key + ": " + value;
            headers = curl_slist_append(headers, header.c_str());
        }
        if (headers) {
            curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        }

        // Execute request
        CURLcode res = curl_easy_perform(curl);

        if (res != CURLE_OK) {
            curl_slist_free_all(headers);
            curl_easy_cleanup(curl);
            if (!state.refusedAddress.empty()) {
                throw std::runtime_error(
                    "Refused to fetch " + request.url + ": " + state.refusedAddress +
                    " is not a public internet address");
            }
            if (state.tooLarge || res == CURLE_FILESIZE_EXCEEDED) {
                throw std::runtime_error(
                    "Response from " + request.url + " exceeds the " +
                    std::to_string(request.maxResponseBytes) + "-byte limit");
            }
            throw std::runtime_error(
                std::string("CURL error: ") + curl_easy_strerror(res));
        }

        long httpCode = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);

        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);

        response.statusCode = static_cast<int>(httpCode);
        response.body = std::move(state.body);
        return response;
    }
};

}  // namespace

void ParseResponseHeaderLine(std::string_view line, HttpResponse& response) {
    // Find the colon separator
    size_t colonPos = line.find(':');
    if (colonPos == std::string_view::npos) {
        return;
    }
    std::string key(line.substr(0, colonPos));
    std::string value(line.substr(colonPos + 1));

    // Trim whitespace from value
    size_t start = value.find_first_not_of(" \t");
    size_t end = value.find_last_not_of(" \t\r\n");
    if (start != std::string::npos && end != std::string::npos) {
        value = value.substr(start, end - start + 1);
    } else {
        value.clear();
    }

    if (IsSetCookie(key)) {
        response.setCookies.push_back(value);
    }
    response.headers[key] = value;
}

bool IsPublicInternetAddress(std::string_view address) {
    // inet_pton wants a NUL-terminated string; an address is short.
    if (address.empty() || address.size() > 64) return false;
    const std::string text(address);

    std::array<uint8_t, 4> v4{};
    if (inet_pton(AF_INET, text.c_str(), v4.data()) == 1) {
        return IsPublicIPv4(v4);
    }

    std::array<uint8_t, 16> v6{};
    if (inet_pton(AF_INET6, text.c_str(), v6.data()) != 1) {
        return false;  // not an address at all: refuse rather than guess
    }
    auto allZero = [&](size_t from, size_t to) {
        for (size_t i = from; i < to; ++i) {
            if (v6[i] != 0) return false;
        }
        return true;
    };
    const std::array<uint8_t, 4> embedded = { v6[12], v6[13], v6[14], v6[15] };
    // ::ffff:a.b.c.d (IPv4-mapped): the connection really goes to a.b.c.d.
    if (allZero(0, 10) && v6[10] == 0xFF && v6[11] == 0xFF) {
        return IsPublicIPv4(embedded);
    }
    if (allZero(0, 12)) {
        // :: (unspecified) and ::1 (loopback); otherwise the deprecated
        // IPv4-compatible ::a.b.c.d, judged by its IPv4 address.
        if (allZero(12, 15) && (v6[15] == 0 || v6[15] == 1)) return false;
        return IsPublicIPv4(embedded);
    }
    if ((v6[0] & 0xFE) == 0xFC) return false;                     // fc00::/7 unique local
    if (v6[0] == 0xFE && (v6[1] & 0xC0) == 0x80) return false;    // fe80::/10 link-local
    if (v6[0] == 0xFE && (v6[1] & 0xC0) == 0xC0) return false;    // fec0::/10 old site-local
    if (v6[0] == 0xFF) return false;                              // ff00::/8 multicast
    return true;
}

HttpClientPtr MakeHttpClient() {
    return std::make_shared<HttpClientImpl>();
}

}  // namespace Http
