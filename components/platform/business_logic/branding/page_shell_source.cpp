#include "business_logic/branding/page_shell_source.h"

#include <cstdlib>
#include <exception>
#include <utility>

#include "business_logic/branding/page_head.h"
#include "util/logging.h"

namespace Branding {

namespace {

// Long enough for CloudFront on a bad day; short enough that a hung request
// gives its thread back.
constexpr long kFetchTimeoutMilliseconds = 10000;

std::string HeaderValue(const Http::HttpResponse& response, std::string_view name) {
    for (const auto& [key, value] : response.headers) {
        if (key.size() != name.size()) {
            continue;
        }
        bool same = true;
        for (std::size_t i = 0; i < key.size() && same; ++i) {
            char a = key[i];
            char b = name[i];
            if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
            same = a == b;
        }
        if (same) {
            return value;
        }
    }
    return std::string();
}

}  // namespace

PageShellSource::PageShellSource(
    Http::HttpClientPtr httpClient,
    std::string url,
    std::chrono::seconds refreshEvery,
    Clock clock)
    : httpClient_(std::move(httpClient)),
      url_(std::move(url)),
      refreshEvery_(refreshEvery),
      clock_(std::move(clock)) {}

std::optional<PageShell> PageShellSource::Current() {
    std::optional<PageShell> previous;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto now = clock_();
        const bool due = !lastAttempt_.has_value() || now - *lastAttempt_ >= refreshEvery_;
        if (!due || fetching_) {
            return shell_;
        }
        fetching_ = true;
        lastAttempt_ = now;
        previous = shell_;
    }
    // Outside the lock: other requests keep using the copy they have.
    Fetch(std::move(previous));
    std::lock_guard<std::mutex> lock(mutex_);
    fetching_ = false;
    return shell_;
}

void PageShellSource::Fetch(std::optional<PageShell> previous) {
    Http::HttpRequest request;
    request.url = url_;
    request.method = "GET";
    request.timeoutMilliseconds = kFetchTimeoutMilliseconds;
    if (previous.has_value() && !previous->etag.empty()) {
        request.headers["If-None-Match"] = previous->etag;
    }

    std::optional<PageShell> fetched;
    try {
        Http::HttpResponse response = httpClient_->Execute(request);
        if (response.statusCode == 304 && previous.has_value()) {
            return;  // unchanged
        }
        if (response.statusCode != 200) {
            LogWarning() << "page shell: " << url_ << " answered " << response.statusCode
                         << "; keeping the last good copy" << std::endl;
            return;
        }
        if (CountSiteHeadBlocks(response.body) != 1) {
            LogWarning() << "page shell: " << url_
                         << " has no single site-head block; keeping the last good copy"
                         << std::endl;
            return;
        }
        fetched = PageShell{std::move(response.body), HeaderValue(response, "ETag")};
    } catch (const std::exception& e) {
        LogWarning() << "page shell: fetching " << url_ << " failed (" << e.what()
                     << "); keeping the last good copy" << std::endl;
        return;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    shell_ = std::move(fetched);
}

PageShellSourcePtr MakePageShellSourceFromEnvironment(Http::HttpClientPtr httpClient) {
    const char* url = std::getenv(kPageShellUrlEnvironmentVariable);
    if (url == nullptr || *url == '\0') {
        return nullptr;
    }
    return std::make_shared<PageShellSource>(std::move(httpClient), std::string(url));
}

}  // namespace Branding
