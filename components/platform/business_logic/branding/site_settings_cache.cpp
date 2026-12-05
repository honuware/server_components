#include "business_logic/branding/site_settings_cache.h"

#include <cstdio>
#include <iterator>

#include "util/secrets/site_settings_generation.h"

namespace Branding {

SiteSettingsCache::SiteSettingsCache(
    std::chrono::seconds maxAge, std::size_t maxEntries, Clock clock)
    : maxAge_(maxAge), maxEntries_(maxEntries), clock_(std::move(clock)) {}

bool SiteSettingsCache::IsCurrent(
    const Entry& entry, std::chrono::steady_clock::time_point now) const {
    return entry.generation == Secrets::SiteSettingsGeneration() &&
        now - entry.builtAt < maxAge_;
}

std::optional<CachedAnswer> SiteSettingsCache::Find(const std::string& key) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = entries_.find(key);
    if (it == entries_.end() || !IsCurrent(it->second, clock_())) {
        return std::nullopt;
    }
    return it->second.answer;
}

void SiteSettingsCache::Store(
    const std::string& key, std::uint64_t generation, CachedAnswer answer) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto now = clock_();
    if (entries_.size() >= maxEntries_ && entries_.find(key) == entries_.end()) {
        for (auto it = entries_.begin(); it != entries_.end();) {
            it = IsCurrent(it->second, now) ? std::next(it) : entries_.erase(it);
        }
        if (entries_.size() >= maxEntries_) {
            entries_.clear();
        }
    }
    entries_[key] = Entry{generation, now, std::move(answer)};
}

std::size_t SiteSettingsCache::Size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.size();
}

std::string MakeEtag(std::string_view body) {
    std::uint64_t hash = 14695981039346656037ULL;
    for (unsigned char c : body) {
        hash ^= c;
        hash *= 1099511628211ULL;
    }
    char text[24];
    std::snprintf(text, sizeof(text), "\"%016llx\"",
                  static_cast<unsigned long long>(hash));
    return text;
}

bool IfNoneMatchMatches(std::string_view ifNoneMatch, std::string_view etag) {
    std::size_t start = 0;
    while (start <= ifNoneMatch.size()) {
        std::size_t comma = ifNoneMatch.find(',', start);
        std::string_view item = ifNoneMatch.substr(
            start, comma == std::string_view::npos ? std::string_view::npos
                                                    : comma - start);
        while (!item.empty() && (item.front() == ' ' || item.front() == '\t')) {
            item.remove_prefix(1);
        }
        while (!item.empty() && (item.back() == ' ' || item.back() == '\t')) {
            item.remove_suffix(1);
        }
        // A weak validator matches too: If-None-Match uses weak comparison.
        if (item.substr(0, 2) == "W/") {
            item.remove_prefix(2);
        }
        if (item == "*" || (!item.empty() && item == etag)) {
            return true;
        }
        if (comma == std::string_view::npos) {
            break;
        }
        start = comma + 1;
    }
    return false;
}

}  // namespace Branding
