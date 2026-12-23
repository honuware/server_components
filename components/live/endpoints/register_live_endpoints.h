#pragma once

namespace Endpoints {

// Adds the live routes (live_sessions.h, live_participation.h, live_signals.h,
// admin_cleanup_live_signals.h). An app that uses live sessions calls it beside
// RegisterVideoEndpoints, before it makes its WebApp; one that doesn't has none of
// them. Calling it twice is harmless.
void RegisterLiveEndpoints();

}  // namespace Endpoints
