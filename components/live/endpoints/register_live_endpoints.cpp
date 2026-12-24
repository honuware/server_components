#include "endpoints/register_live_endpoints.h"

#include "endpoints/admin_cleanup_live_signals.h"
#include "endpoints/live_participation.h"
#include "endpoints/live_sessions.h"
#include "endpoints/live_signals.h"

namespace Endpoints {

void RegisterLiveEndpoints() {
    RegisterLiveSessionRoutes();
    RegisterLiveParticipationRoutes();
    RegisterLiveSignalRoutes();
    RegisterLiveCleanupRoute();
}

}  // namespace Endpoints
