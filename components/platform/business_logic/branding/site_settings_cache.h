#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include "business_logic/branding/page_sources.h"

namespace Branding {

// One finished answer built from a site's settings, and the ETag it is sent
// with. A page also keeps where its styles and fonts come from, so that a page
// from the cache is sent with the same security policy as a new one.
struct CachedAnswer {
    std::string body;
    std::string etag;
    PageSources sources = {};
};

// Beta feedback 9.2 and 9.4 — keeps finished answers built from a site's
// public settings: /api/site_info, and the page head the server fills in.
// Keys are the caller's ("site_info|<site>", "page|<site>|<address>").
//
// An answer is handed back only while BOTH hold:
//   * it is younger than `maxAge` (60 s), so a write made by another server
//     process shows within a minute; and
//   * Secrets::SiteSettingsGeneration() still equals the value the caller
//     read before building it, so a write in THIS process shows at once.
//     Reading the number before building, not after, means a write that
//     lands mid-build leaves the entry already stale rather than fresh.
//
// Holds at most `maxEntries`; when full, expired entries go first and, if
// none have, everything does (page addresses come from the outside world, so
// the key space is not ours to bound). Thread-safe. One per WebApp, so each
// test starts empty.
class SiteSettingsCache {
public:
    using Clock = std::function<std::chrono::steady_clock::time_point()>;

    explicit SiteSettingsCache(
        std::chrono::seconds maxAge = std::chrono::seconds(60),
        std::size_t maxEntries = 2000,
        Clock clock = &std::chrono::steady_clock::now);
    SiteSettingsCache(const SiteSettingsCache&) = delete;
    SiteSettingsCache& operator=(const SiteSettingsCache&) = delete;

    std::optional<CachedAnswer> Find(const std::string& key) const;
    void Store(const std::string& key, std::uint64_t generation, CachedAnswer answer);
    std::size_t Size() const;

private:
    struct Entry {
        std::uint64_t generation = 0;
        std::chrono::steady_clock::time_point builtAt;
        CachedAnswer answer;
    };

    bool IsCurrent(const Entry& entry, std::chrono::steady_clock::time_point now) const;

    std::chrono::seconds maxAge_;
    std::size_t maxEntries_;
    Clock clock_;
    mutable std::mutex mutex_;
    std::map<std::string, Entry> entries_;
};

// A strong ETag for `body`: a 64-bit FNV-1a hash, quoted, as HTTP wants it.
std::string MakeEtag(std::string_view body);

// True when an If-None-Match header names `etag` (a list, or "*").
bool IfNoneMatchMatches(std::string_view ifNoneMatch, std::string_view etag);

}  // namespace Branding
