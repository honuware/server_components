#include "endpoints/register_video_endpoints.h"

#include "endpoints/chapters.h"
#include "endpoints/manage_video_library.h"
#include "endpoints/manage_videos.h"
#include "endpoints/security_headers.h"
#include "endpoints/video_library.h"
#include "endpoints/video_saved.h"
#include "endpoints/video_templates.h"
#include "endpoints/video_transcripts.h"
#include "endpoints/watch_videos.h"
#include "endpoints/web_app.h"

namespace Endpoints {

namespace {

// Not a route: a video can be a file on any site, so an app with the video routes
// needs a page policy that lets the file play. Each WebApp is told as it gets the
// routes, so it can't have one without the other.
class VideoFilePolicy : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        webApp->GetApp().get_middleware<SecurityHeaders>().AllowVideoFilesFromOtherSites();
    }
};

}  // namespace

void RegisterVideoEndpoints() {
    RegisterWatchVideosRoutes();
    RegisterManageVideosRoutes();
    RegisterVideoTemplateRoutes();
    RegisterChapterRoutes();
    RegisterVideoLibraryRoutes();
    RegisterVideoSavedRoutes();
    RegisterManageVideoLibraryRoutes();
    RegisterVideoTranscriptRoutes();
    static VideoFilePolicy videoFilePolicy;
}

}  // namespace Endpoints
