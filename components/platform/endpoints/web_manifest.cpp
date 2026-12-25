#include "web_manifest.h"

#include <cstdint>
#include <exception>
#include <optional>
#include <string>
#include <vector>

#include "business_logic/tenancy/tenant_header.h"
#include "endpoint_auth_helper.h"
#include "site_info.h"
#include "web_app.h"
#include "business_logic/branding/site_settings_cache.h"
#include "business_logic/branding/web_manifest.h"
#include "business_logic/tenancy/tenant_context.h"
#include "db_schema/site_assets.h"
#include "sql_util/database_access/transaction.h"
#include "sql_util/table_helpers/site_assets.h"
#include "util/error_response.h"
#include "util/image_resize.h"
#include "util/json_value.h"
#include "util/secrets/site_settings_generation.h"

namespace Endpoints {

namespace {

// A browser reads these rarely; an hour keeps them cheap and still current.
constexpr const char* kCacheControl = "public, max-age=3600";

struct LogoImage {
    ImageResize::ImageType type = ImageResize::IMAGE_TYPE_PNG;
    // Only filled when asked for: the manifest needs to know a logo can be
    // resized, not to carry its bytes.
    std::string bytes;
};

// The logo, when it is a PNG or JPEG site asset that still exists.
std::optional<LogoImage> LoadLogoImage(
    EndpointAuthHelper& endpointAuthHelper, const std::string& assetName, bool withBytes) {
    if (assetName.empty()) {
        return std::nullopt;
    }
    std::optional<LogoImage> logo;
    endpointAuthHelper.GetTransactionProvider()->RunInTransaction(
        [&](Transaction& transaction) {
            TableHelpers::SiteAssets assets(endpointAuthHelper.GetDatabaseHelper());
            KeyValueTable row = assets.GetAssetByName(transaction, assetName);
            if (row.empty()) {
                return;
            }
            auto type = row.find(std::string(DbSchema::kSiteAssetType));
            if (type == row.end() || !Branding::CanMakeIconFromImageType(type->second)) {
                return;
            }
            LogoImage found;
            found.type = type->second == "jpeg" ? ImageResize::IMAGE_TYPE_JPEG
                                                : ImageResize::IMAGE_TYPE_PNG;
            if (withBytes) {
                found.bytes = assets.GetAssetBytes(transaction, assetName);
                if (found.bytes.empty()) {
                    return;
                }
            }
            logo = std::move(found);
        });
    return logo;
}

void HandleManifest(WebApp* webApp, const crow::request& req, crow::response& resp) {
    try {
        EndpointAuthHelper endpointAuthHelper(*webApp, req, resp);
        endpointAuthHelper.InitializeTenantOnly();
        const std::string body = GetWebManifest(*webApp, endpointAuthHelper);
        resp.code = 200;
        resp.set_header("Content-Type", "application/manifest+json; charset=utf-8");
        resp.set_header("Cache-Control", kCacheControl);
        resp.set_header("Vary", Tenancy::kSiteVary);
        resp.write(body);
    }
    catch (const std::exception& e) {
        resp = ErrorResponse::InternalError(e.what());
    }
    resp.end();
}

void HandleIcon(WebApp* webApp, const crow::request& req, crow::response& resp, int size) {
    try {
        EndpointAuthHelper endpointAuthHelper(*webApp, req, resp);
        endpointAuthHelper.InitializeTenantOnly();
        const std::string png = GetSiteIconPng(*webApp, endpointAuthHelper, size);
        if (png.empty()) {
            resp = ErrorResponse::NotFound("No such icon");
            resp.end();
            return;
        }
        const std::string etag = Branding::MakeEtag(png);
        resp.set_header("Cache-Control", kCacheControl);
        resp.set_header("Vary", Tenancy::kSiteVary);
        resp.set_header("ETag", etag);
        // Our own bytes, but the logo behind them was an admin's upload.
        resp.set_header("X-Content-Type-Options", "nosniff");
        if (Branding::IfNoneMatchMatches(req.get_header_value("If-None-Match"), etag)) {
            resp.code = 304;
        } else {
            resp.code = 200;
            resp.set_header("Content-Type", "image/png");
            resp.write(png);
        }
    }
    catch (const std::exception& e) {
        resp = ErrorResponse::InternalError(e.what());
    }
    resp.end();
}

class SetupRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/manifest.webmanifest")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    HandleManifest(webApp, req, resp);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/site_icon/<int>")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp, int size) {
                    HandleIcon(webApp, req, resp, size);
                });
    }
} g_setupRouting;

}  // namespace

std::string GetWebManifest(WebApp& webApp, EndpointAuthHelper& endpointAuthHelper) {
    Branding::CachedAnswer answer =
        GetCachedSiteInfo(webApp, endpointAuthHelper, /*fresh=*/false);
    const Json::Value siteInfo = Json::Value::FromText(answer.body);
    Branding::WebManifestInput input = Branding::ManifestInputFromSiteInfo(siteInfo);
    // Icons are listed only when the icon route can serve them: a logo of the
    // right type that the server can't decode would otherwise be named in the
    // manifest and 404, and Chrome drops a manifest whose icons don't load.
    // The icon is kept in the cache (an undecodable logo too, as nothing), so
    // asking costs one decode per logo, not one per request.
    input.hasIcons =
        !GetSiteIconPng(webApp, endpointAuthHelper, Branding::kManifestIconSizes[0]).empty();
    return Branding::BuildWebManifest(input).ToString();
}

std::string GetSiteIconPng(
    WebApp& webApp, EndpointAuthHelper& endpointAuthHelper, int size) {
    if (!Branding::IsManifestIconSize(size)) {
        return std::string();
    }
    Branding::CachedAnswer answer =
        GetCachedSiteInfo(webApp, endpointAuthHelper, /*fresh=*/false);
    const Json::Value siteInfo = Json::Value::FromText(answer.body);
    std::optional<LogoImage> logo = LoadLogoImage(
        endpointAuthHelper, Branding::LogoAssetNameFromSiteInfo(siteInfo),
        /*withBytes=*/true);
    if (!logo) {
        return std::string();
    }
    const ImageResize::RgbColor background = Branding::IconBackgroundFromSiteInfo(siteInfo);

    // Keyed by what the icon is made from (a hash of the logo's bytes), so a
    // logo replaced in place gets a new icon and the resize isn't repeated for
    // every visitor's first request.
    const Tenancy::TenantContext& tenant = endpointAuthHelper.GetTenantContext();
    const std::string key = "site_icon|" + tenant.siteKey + "|" + tenant.databaseName + "|" +
        std::to_string(size) + "|" + Branding::MakeEtag(logo->bytes) + "|" +
        std::to_string(background.red) + "," + std::to_string(background.green) + "," +
        std::to_string(background.blue);
    Branding::SiteSettingsCache& cache = webApp.GetSiteSettingsCache();
    if (std::optional<Branding::CachedAnswer> kept = cache.Find(key)) {
        return kept->body;
    }
    const std::uint64_t generation = Secrets::SiteSettingsGeneration();
    Branding::CachedAnswer icon;
    try {
        const std::vector<char> source(logo->bytes.begin(), logo->bytes.end());
        const std::vector<char> png =
            ImageResize::MakeSquareIcon(source, logo->type, size, background);
        icon.body.assign(png.begin(), png.end());
    }
    catch (const std::exception&) {
        // A file that isn't the image its type says: no icon, not a 500. Kept
        // as an empty answer, so the next request doesn't decode it again.
        cache.Store(key, generation, Branding::CachedAnswer{});
        return std::string();
    }
    icon.etag = Branding::MakeEtag(icon.body);
    cache.Store(key, generation, icon);
    return icon.body;
}

}  // namespace Endpoints
