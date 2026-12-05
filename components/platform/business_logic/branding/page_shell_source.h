#pragma once

#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "util/http/http_client.h"

namespace Branding {

// One copy of the shell and the tag it was sent with.
struct PageShell {
    std::string html;
    std::string etag;
};

// Beta feedback 9.4 — the server's copy of the UI build's index.html, the
// template every page is filled into.
//
// `deploy_ui.sh` uploads the built file as `shell/index.html`, and this fetches
// it through CloudFront: once when first asked, then at most once a minute,
// with If-None-Match, so an unchanged file costs a 304. A UI deploy therefore
// reaches every server within a minute, and the script names the page loads
// always match the live build.
//
// A failed fetch (an error, a timeout, a non-200, or a file without exactly
// one `site-head` block) keeps the last good copy. Before the first success
// there is no copy, and the page route answers 503 — CloudFront then serves
// its own last good page.
//
// Thread-safe. Only one request at a time fetches; the others carry on with
// the copy they have, so a slow fetch never holds up page loads once the
// first copy is in.
class PageShellSource {
public:
    using Clock = std::function<std::chrono::steady_clock::time_point()>;

    PageShellSource(
        Http::HttpClientPtr httpClient,
        std::string url,
        std::chrono::seconds refreshEvery = std::chrono::seconds(60),
        Clock clock = &std::chrono::steady_clock::now);
    PageShellSource(const PageShellSource&) = delete;
    PageShellSource& operator=(const PageShellSource&) = delete;

    // The latest good copy, fetching first when a minute has passed since the
    // last try (or there has been none). nullopt until a fetch has succeeded.
    std::optional<PageShell> Current();

    const std::string& Url() const { return url_; }

private:
    void Fetch(std::optional<PageShell> previous);

    Http::HttpClientPtr httpClient_;
    std::string url_;
    std::chrono::seconds refreshEvery_;
    Clock clock_;

    std::mutex mutex_;
    std::optional<PageShell> shell_;
    std::optional<std::chrono::steady_clock::time_point> lastAttempt_;
    bool fetching_ = false;
};

using PageShellSourcePtr = std::shared_ptr<PageShellSource>;

// The environment variable that names the shell's address
// (e.g. https://studio.example/shell/index.html).
inline constexpr const char* kPageShellUrlEnvironmentVariable = "HONUWARE_SHELL_URL";

// A source for HONUWARE_SHELL_URL, or nullptr when it is unset or empty. Unset
// (local development, where `ng serve` serves the pages) means no page route:
// addresses outside /api/ get Crow's 404, as before 9.4.
PageShellSourcePtr MakePageShellSourceFromEnvironment(Http::HttpClientPtr httpClient);

}  // namespace Branding
