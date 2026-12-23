#include "endpoints/register_video_endpoints.h"

#include "endpoints/chapters.h"
#include "endpoints/manage_videos.h"
#include "endpoints/video_templates.h"
#include "endpoints/watch_videos.h"

namespace Endpoints {

void RegisterVideoEndpoints() {
    RegisterWatchVideosRoutes();
    RegisterManageVideosRoutes();
    RegisterVideoTemplateRoutes();
    RegisterChapterRoutes();
}

}  // namespace Endpoints
