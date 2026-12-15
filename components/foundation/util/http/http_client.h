#pragma once

#include <cstddef>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace Http {

struct HttpResponse {
    int statusCode = 0;
    std::string body;
    // One value per header name: a header the server sends twice keeps only
    // its LAST value here.
    std::map<std::string, std::string> headers;
    // Every Set-Cookie header, in the order received. Set-Cookie is the one
    // header a server routinely repeats -- /api/login sends the session cookie
    // AND the csrft cookie -- so it cannot rely on `headers` alone. That map
    // kept only the last one, so the scheduler helper never had the csrft
    // cookie, and every scheduled job was refused by CsrfGuard from 10/8/2026.
    std::vector<std::string> setCookies;
};

// Parses one raw response-header line ("Name: value\r\n") into `response`:
// into `headers`, and also onto `setCookies` when the name is Set-Cookie (in
// any case). Lines without a colon -- the status line, the blank line that
// ends the headers -- are ignored. The libcurl client calls this per line;
// exposed so the parsing can be tested without a network.
void ParseResponseHeaderLine(std::string_view line, HttpResponse& response);

struct HttpRequest {
    std::string url;
    std::string method;  // "GET", "POST", etc.
    std::string body;
    std::map<std::string, std::string> headers;
    // Beta feedback 9.4: the longest the whole request may take, after which
    // Execute throws. 0 (the default) means no limit, as before. The page shell
    // fetch sets one so a hung CloudFront request can't hold a server thread.
    long timeoutMilliseconds = 0;

    // H14 (CommunityFinder EV6) -- the options for fetching a URL someone else
    // chose, such as an admin-entered feed. Every default keeps the behavior
    // every existing caller relies on.
    //
    // The longest the connection itself may take. 0 (the default) leaves
    // curl's own default (300 s).
    long connectTimeoutMilliseconds = 0;
    // The most body bytes Execute accepts, counted AFTER any decompression, so
    // a small compressed body can't inflate past it. Past it, Execute throws.
    // 0 (the default) means no limit.
    size_t maxResponseBytes = 0;
    // Offer every compression curl supports (Accept-Encoding) and decode the
    // body. Off by default: a caller then sees exactly the bytes sent.
    bool acceptCompressed = false;
    // Only http and https, and only to a public internet address: no private,
    // loopback, link-local, carrier-grade NAT or cloud-metadata address (see
    // IsPublicInternetAddress). Checked against the address curl actually
    // connected to, after DNS, so a name that resolves to an inside address
    // (DNS rebinding) is refused too. A refused request throws before anything
    // is sent.
    bool webOnly = false;
    // Redirects are never followed, with or without these options: a 3xx comes
    // back as the response, Location header and all, so a caller that follows
    // it can check each hop the way it checked the first.
};

// H14: true when `address` (a numeric IPv4 or IPv6 address, as curl reports
// the address it connected to) is on the public internet. False for anything
// else, an unparseable string included:
//   IPv4  0/8, 10/8, 100.64/10, 127/8, 169.254/16 (incl. the 169.254.169.254
//         cloud metadata address), 172.16/12, 192.0.0/24, 192.168/16,
//         198.18/15, 224/4 (multicast) and 240/4 (reserved, broadcast);
//   IPv6  ::, ::1, fc00::/7, fe80::/10, fec0::/10, ff00::/8, and an IPv4
//         address embedded as ::ffff:a.b.c.d or ::a.b.c.d, judged as IPv4.
bool IsPublicInternetAddress(std::string_view address);

class HttpClient {
public:
    virtual ~HttpClient() = default;

    virtual HttpResponse Execute(const HttpRequest& request) = 0;

protected:
    HttpClient() = default;
    HttpClient(const HttpClient&) = default;
    HttpClient& operator=(const HttpClient&) = default;
};

using HttpClientPtr = std::shared_ptr<HttpClient>;

// Factory for production implementation (uses libcurl)
HttpClientPtr MakeHttpClient();

}  // namespace Http
