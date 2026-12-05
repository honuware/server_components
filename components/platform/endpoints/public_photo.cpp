#include "public_photo.h"

#include <exception>
#include <string>

#include "endpoints/endpoint_auth_helper.h"
#include "endpoints/public_photo_tables.h"
#include "business_logic/images/image_helper.h"
#include "util/error_response.h"

namespace Endpoints {
namespace {

// The stamp is in the address, so the bytes at an address never change.
constexpr const char* kImmutableCacheControl = "public, max-age=31536000, immutable";
// The redirect to the current stamp: short, so a replaced photo shows within a
// minute on pages that name it without a stamp.
constexpr const char* kRedirectCacheControl = "public, max-age=60";

void HandleGet(
    WebApp* webApp,
    const crow::request& req,
    crow::response& resp,
    const std::string& tableName,
    int64_t tableItemId,
    int width,
    int height) {
    try {
        EndpointAuthHelper endpointAuthHelper(*webApp, req, resp);
        endpointAuthHelper.InitializeTenantOnly();
        GetPublicPhoto(endpointAuthHelper, req, resp, tableName, tableItemId, width, height);
    }
    catch (std::exception& e) {
        resp = ErrorResponse::InternalError(e.what());
    }
    resp.end();
}

class SetupRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/public_photo/<string>/<int>/<int>/<int>")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp,
                    const std::string& tableName, int64_t tableItemId,
                    int width, int height) {
                    HandleGet(webApp, req, resp, tableName, tableItemId, width, height);
                });
    }
} g_setupRouting;

}  // namespace

std::string PublicPhotoPath(
    std::string_view tableName, int64_t tableItemId, int width, int height, int64_t stamp) {
    return "/api/public_photo/" + std::string(tableName) + "/" + std::to_string(tableItemId) +
        "/" + std::to_string(width) + "/" + std::to_string(height) + "?v=" + std::to_string(stamp);
}

void GetPublicPhoto(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp,
    std::string_view tableName,
    int64_t tableItemId,
    int width,
    int height) {
    if (width <= 0 || height <= 0) {
        resp = ErrorResponse::BadRequest("Width and height must be positive");
        return;
    }
    auto publicPhotoTables = endpointAuthHelper.GetService<PublicPhotoTables>();
    if (!publicPhotoTables || !publicPhotoTables->Contains(tableName)) {
        resp = ErrorResponse::NotFound("No such public photo");
        return;
    }
    auto transactionProvider = endpointAuthHelper.GetTransactionProvider();
    if (!transactionProvider) {
        resp = ErrorResponse::InternalError("Database unavailable");
        return;
    }
    DatabaseHelper databaseHelper = endpointAuthHelper.GetDatabaseHelper();
    Images::ImageHelper imageHelper(databaseHelper, endpointAuthHelper.GetSecretsHelper());
    const char* requestedStamp = req.url_params.get("v");

    transactionProvider->RunInTransaction([&](Transaction& transaction) {
        if (!publicPhotoTables->IsRowPublic(databaseHelper, transaction, tableName, tableItemId)) {
            resp = ErrorResponse::NotFound("No such public photo");
            return;
        }
        std::optional<Images::SourcePhotoInfo> source =
            imageHelper.GetSourcePhotoForItem(transaction, tableName, tableItemId);
        if (!source.has_value()) {
            resp = ErrorResponse::NotFound("No photo found for item");
            return;
        }
        const std::string stamp = std::to_string(source->lastUpdatedAtUs);
        if (requestedStamp == nullptr || stamp != requestedStamp) {
            // The address as asked, with the current stamp. Relative, so it
            // works behind CloudFront and through ng serve's proxy alike.
            resp.code = 302;
            resp.set_header("Location",
                PublicPhotoPath(tableName, tableItemId, width, height, source->lastUpdatedAtUs));
            resp.set_header("Cache-Control", kRedirectCacheControl);
            return;
        }

        imageHelper.ClampToMaxScaledSize(transaction, width, height);
        Images::ScaledPhotoResult scaled =
            imageHelper.GetOrCreateScaledPhoto(transaction, source->id, width, height);
        if (!scaled.success) {
            resp = ErrorResponse::NotFound(scaled.errorMessage);
            return;
        }
        resp.code = 200;
        resp.set_header("Content-Type", Images::ImageMimeType(scaled.photo.type));
        // The SVG rule (get_scaled_photo.cpp): every render path is passive,
        // and nosniff stops a browser re-deciding the type.
        resp.set_header("X-Content-Type-Options", "nosniff");
        resp.set_header("Cache-Control", kImmutableCacheControl);
        resp.set_header("ETag", "\"" + stamp + "\"");
        resp.body.assign(scaled.photo.bytes.begin(), scaled.photo.bytes.end());
    });
}

}  // namespace Endpoints
