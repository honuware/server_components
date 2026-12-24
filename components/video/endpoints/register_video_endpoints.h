#pragma once

namespace Endpoints {

// Adds the video routes to every WebApp made afterwards. An app that uses video
// calls it once at startup, beside RegisterFrameworkEndpoints(); an app that
// doesn't has no video route, even with this library linked. Calling it again
// does nothing more.
//
// It also lets those WebApps' pages play a video file from another site
// (SecurityHeaders::AllowVideoFilesFromOtherSites): a video's address may be one.
void RegisterVideoEndpoints();

}  // namespace Endpoints
