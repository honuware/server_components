#include "leaked_password_checker.h"

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

#include <openssl/evp.h>

#include "util/logging.h"

namespace Auth {

namespace {

constexpr std::string_view kRangeUrl = "https://api.pwnedpasswords.com/range/";
constexpr std::size_t kPrefixLength = 5;
// A padded answer is about 60 KB.
constexpr std::size_t kMaxResponseBytes = 1024 * 1024;

// The password's SHA-1 as 40 upper-case hex digits, as the service writes them;
// "" when OpenSSL can't make one.
std::string Sha1Hex(std::string_view text) {
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int length = 0;
    if (EVP_Digest(text.data(), text.size(), digest, &length, EVP_sha1(), nullptr) != 1) {
        return {};
    }
    constexpr char kDigits[] = "0123456789ABCDEF";
    std::string hex;
    hex.reserve(length * 2);
    for (unsigned int i = 0; i < length; ++i) {
        hex += kDigits[digest[i] >> 4];
        hex += kDigits[digest[i] & 0x0F];
    }
    return hex;
}

// `body` has a line per hash: its last 35 digits, a colon, and how often it was
// leaked. With Add-Padding some lines are made up, and those have a count of 0.
bool ListsAsLeaked(std::string_view body, std::string_view suffix) {
    while (!body.empty()) {
        const std::size_t end = body.find('\n');
        const std::string_view line = body.substr(0, end);
        body = end == std::string_view::npos ? std::string_view() : body.substr(end + 1);
        if (line.size() > suffix.size() && line[suffix.size()] == ':'
            && line.starts_with(suffix)) {
            const std::string_view countText = line.substr(suffix.size() + 1);
            std::int64_t count = 0;
            std::from_chars(countText.data(), countText.data() + countText.size(), count);
            return count > 0;
        }
    }
    return false;
}

// Never the hash, or any part of it: an exception's text can have the address in
// it, so that isn't logged either.
void LogNotChecked(std::string_view reason) {
    LogWarning() << "[leaked_password] event=not_checked reason=" << reason << "\n";
}

}  // namespace

PwnedPasswordsChecker::PwnedPasswordsChecker(Http::HttpClientPtr httpClient)
    : httpClient_(std::move(httpClient)) {}

bool PwnedPasswordsChecker::IsLeaked(std::string_view password) {
    try {
        const std::string hash = Sha1Hex(password);
        if (hash.empty()) {
            LogNotChecked("no_sha1");
            return false;
        }
        Http::HttpRequest request;
        request.method = "GET";
        request.url = std::string(kRangeUrl) + hash.substr(0, kPrefixLength);
        // Without padding, the answer's length would say which prefix was asked.
        request.headers["Add-Padding"] = "true";
        // The service refuses a request without one. It names no studio.
        request.headers["User-Agent"] = "honuware-server";
        request.timeoutMilliseconds = kTimeoutMilliseconds;
        request.connectTimeoutMilliseconds = kTimeoutMilliseconds;
        request.maxResponseBytes = kMaxResponseBytes;

        const Http::HttpResponse response = httpClient_->Execute(request);
        if (response.statusCode != 200) {
            LogNotChecked("status_" + std::to_string(response.statusCode));
            return false;
        }
        return ListsAsLeaked(response.body, std::string_view(hash).substr(kPrefixLength));
    } catch (...) {
        LogNotChecked("no_answer");
        return false;
    }
}

}  // namespace Auth
