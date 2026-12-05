#pragma once

#include <cstdint>

namespace Secrets {

// Beta feedback 9.2 — a number that goes up whenever this process writes
// something a site's public settings are built from: a config secret, a site
// font, or (through the app) a row an app's site-info block reads.
//
// Caches of those settings (the site_info answer, the filled-in page head)
// remember the number they were built at and are rebuilt once it has moved.
// It is process-wide and only ever goes up, so a write in one transaction can
// clear more than it needs to (every site's entry, and even when that
// transaction later rolls back), never less. Other processes do not see it;
// their copies expire on their own (60 s).
std::uint64_t SiteSettingsGeneration();

// Called by every write path named above.
void NoteSiteSettingsChanged();

}  // namespace Secrets
