#pragma once

#include <string>

class EndpointAuthHelper;
class WebApp;

namespace Endpoints {

// VAMP 16 — Add to Home Screen. `GET /manifest.webmanifest` is the site's web
// app manifest: its name, the Site Theme's colours, and two icons made from its
// logo. `GET /api/site_icon/<size>` serves those icons (192 and 512 only).
//
// Served the way robots.txt is: outside /api/ because that's where a browser
// looks, public, reading no session, per site, and kept an hour. There is no
// service worker; the manifest is what lets a phone add the site to its home
// screen and open it full screen.
//
// The icons need a logo the server can resize: a PNG or JPEG site asset (what a
// theme import or the Site Theme page stores). With any other logo (none, an
// address elsewhere, an SVG, or a PNG that can't be decoded) the manifest simply
// has no `icons`, and the icon route answers 404.
std::string GetWebManifest(WebApp& webApp, EndpointAuthHelper& endpointAuthHelper);

// The PNG for `size`, or an empty string when the site has nothing to make one
// from (the route answers 404) — and a `size` that isn't offered is the same.
std::string GetSiteIconPng(
    WebApp& webApp, EndpointAuthHelper& endpointAuthHelper, int size);

}  // namespace Endpoints
