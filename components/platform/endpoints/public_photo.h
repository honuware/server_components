#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include <crow.h>

#include "endpoints/endpoint_auth_helper.h"

namespace Endpoints {

// Beta feedback 9.8 — GET /api/public_photo/<table>/<id>/<width>/<height>?v=<stamp>
//
// A public picture that CloudFront and the browser may keep for a year. It
// serves only the rows get_scaled_photo already serves signed out (the app's
// PublicPhotoTables, and its per-row rule); anything else, a private table or
// a row the rule refuses, is 404. People's own photos stay on get_scaled_photo.
//
// `v` is the photo's update stamp, so a replaced photo has a new address:
//  - `v` matches: the scaled bytes, `public, max-age=31536000, immutable`.
//  - `v` missing or stale: a 302 to the same address with the current `v`,
//    kept for 60 s, so a page can name a picture without knowing its stamp
//    and still find a replacement within a minute.
//
// It reads no session cookie and sets none, so a cached answer is the same
// for everyone; the site key picks the studio, and CloudFront keys on it.
void GetPublicPhoto(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp,
    std::string_view tableName,
    int64_t tableItemId,
    int width,
    int height);

// The address of a public photo with its stamp: what the redirect points at.
std::string PublicPhotoPath(
    std::string_view tableName, int64_t tableItemId, int width, int height, int64_t stamp);

}  // namespace Endpoints
