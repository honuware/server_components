#include "util/secrets/site_settings_generation.h"

#include <atomic>

namespace Secrets {

namespace {

std::atomic<std::uint64_t>& Generation() {
    static std::atomic<std::uint64_t> generation{0};
    return generation;
}

}  // namespace

std::uint64_t SiteSettingsGeneration() {
    return Generation().load(std::memory_order_acquire);
}

void NoteSiteSettingsChanged() {
    Generation().fetch_add(1, std::memory_order_acq_rel);
}

}  // namespace Secrets
