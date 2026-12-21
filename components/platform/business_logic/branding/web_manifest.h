#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "util/image_resize.h"
#include "util/json_value.h"

namespace Branding {

// VAMP 16 — Add to Home Screen. What a browser needs to offer a site as an app:
// `GET /manifest.webmanifest`, built from the site's name, its Site Theme and
// its logo. No service worker, so this is "add a shortcut that opens full
// screen", not an offline app.
//
// The pieces are pure so they can be tested without a server; the endpoint
// (endpoints/web_manifest.cpp) reads the site's settings and calls them.

// The two icon sizes Chrome asks for (192 for the launcher, 512 for the splash
// screen). `GET /api/site_icon/<size>` serves exactly these and refuses the rest.
inline constexpr int kManifestIconSizes[] = {192, 512};
bool IsManifestIconSize(int size);

// The colour an icon sits on when the logo is see-through or doesn't fill the
// square, and the manifest's `background_color` when the theme sets none.
inline constexpr ImageResize::RgbColor kDefaultIconBackground{255, 255, 255};

struct WebManifestInput {
    // The site's name, as `display_name` in site_info.
    std::string name;
    // "#RRGGBB", or empty to leave the key out and let the browser pick.
    std::string themeColor;
    std::string backgroundColor;
    // Whether `/api/site_icon/<size>` will answer, which the endpoint knows.
    bool hasIcons = false;
};

// A name short enough for under a home-screen icon: the whole name when it is
// twelve characters or fewer, otherwise its first word when that fits,
// otherwise its first twelve (never splitting a multi-byte character).
std::string ManifestShortName(std::string_view name);

// "#RRGGBB" or "#RGB" to its channels; nothing for anything else.
std::optional<ImageResize::RgbColor> ParseHexColor(std::string_view text);

// What the manifest says about a site, from its site_info answer: the name, the
// header band's colour for `theme_color` (the browser's own bar matches the
// header; the brand colour when a site sets no header colour), and the page
// background for `background_color`. An unset token stays unset.
WebManifestInput ManifestInputFromSiteInfo(const Json::Value& siteInfo);

// The site asset the logo points at: "logo.png" for "/api/site_asset/logo.png".
// Empty for no logo, for the app's bundled one, and for a logo hosted elsewhere,
// none of which the server can resize.
std::string LogoAssetNameFromSiteInfo(const Json::Value& siteInfo);

// The icon is made from a PNG or a JPEG; the other stored image types (GIF, WebP,
// SVG) can't be resized here.
bool CanMakeIconFromImageType(std::string_view imageType);

// The background an icon is made on: the theme's page background, or white.
ImageResize::RgbColor IconBackgroundFromSiteInfo(const Json::Value& siteInfo);

Json::Value BuildWebManifest(const WebManifestInput& input);

}  // namespace Branding
