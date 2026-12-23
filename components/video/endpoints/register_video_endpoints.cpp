#include "endpoints/register_video_endpoints.h"

#include "endpoints/manage_videos.h"
#include "endpoints/watch_videos.h"

namespace Endpoints {

void RegisterVideoEndpoints() {
    RegisterWatchVideosRoutes();
    RegisterManageVideosRoutes();
}

}  // namespace Endpoints
