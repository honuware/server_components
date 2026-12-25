#include "site_info.h"

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "business_logic/tenancy/tenant_header.h"
#include "endpoint_auth_helper.h"
#include "web_app.h"
#include "business_logic/branding/site_content_slots.h"
#include "business_logic/branding/site_info_app_blocks.h"
#include "business_logic/branding/site_theme_tokens.h"
#include "business_logic/tenancy/tenant_context.h"
#include "sql_util/database_access/transaction.h"
#include "util/error_response.h"
#include "util/mail/tenant_branding.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper.h"
#include "util/secrets/site_settings_generation.h"
#include "util/types.h"

namespace Endpoints {

namespace {

// True when the request asks for a fresh answer (`Cache-Control: no-cache`, as
// the SPA sends right after a manage page saves a setting).
bool WantsFreshAnswer(const crow::request& req) {
    std::string cacheControl = StringToLower(req.get_header_value("Cache-Control"));
    return cacheControl.find("no-cache") != std::string::npos ||
        cacheControl.find("max-age=0") != std::string::npos;
}

void HandleGet(WebApp* webApp, const crow::request& req, crow::response& resp) {
    try {
        EndpointAuthHelper endpointAuthHelper(*webApp, req, resp);
        endpointAuthHelper.Initialize();
        Branding::CachedAnswer answer = GetCachedSiteInfo(
            *webApp, endpointAuthHelper, WantsFreshAnswer(req));

        // Beta feedback 9.2 — held for a minute, then revalidated.
        //
        // History: `max-age=300` once hid an admin's own colour change for five
        // minutes (8/14/2026), so this went to `no-cache`. A minute is the
        // compromise 9.2 settled on: the SPA remembers the answer between
        // visits and asks with `no-cache` right after a manage page saves, so
        // the person who made the change sees it at once, and a visitor sees
        // it within a minute. The ETag makes the revalidation a 304.
        resp.set_header("Cache-Control", "public, max-age=60");
        // This body is tenant-specific and control mode picks the tenant from a
        // request header, which is NOT part of a shared cache's key by default.
        // Without this, one studio's branding could be served to another.
        resp.set_header("Vary", Tenancy::kSiteVary);
        resp.set_header("ETag", answer.etag);
        if (Branding::IfNoneMatchMatches(
                req.get_header_value("If-None-Match"), answer.etag)) {
            resp.code = 304;
        } else {
            resp.code = 200;
            resp.set_header("Content-Type", "application/json");
            resp.write(answer.body);
        }
    }
    catch (std::exception& e) {
        resp = ErrorResponse::InternalError(e.what());
    }
    resp.end();
}

class SetupRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/site_info")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    HandleGet(webApp, req, resp);
                });
    }
} g_setupRouting;

}  // namespace

Json::Value BuildSiteInfoResponse(
    std::string_view displayName,
    std::string_view websiteUrl,
    std::string_view logoUrl,
    const KeyValueTable& content,
    const KeyValueTable& theme,
    const Branding::SiteFontInventory& fonts,
    const Json::JsonObject& appBlocks) {
    Json::JsonArray preconnects;
    for (const Branding::FontPreconnect& preconnect : fonts.preconnects) {
        preconnects.push_back(Json::Value(Json::JsonObject{
            {"href", Json::Value(preconnect.href)},
            {"crossorigin", Json::Value(preconnect.crossorigin)},
        }));
    }
    Json::JsonArray stylesheets;
    for (const std::string& url : fonts.stylesheets) {
        stylesheets.push_back(Json::Value(url));
    }
    Json::JsonArray faces;
    for (const Branding::FontFaceDescriptor& face : fonts.faces) {
        faces.push_back(Json::Value(Json::JsonObject{
            {"family", Json::Value(face.family)},
            {"weight", Json::Value(static_cast<int64_t>(face.weight))},
            {"style", Json::Value(face.style)},
            {"format", Json::Value(face.format)},
            {"url", Json::Value(face.url)},
        }));
    }

    return Json::Value(Json::JsonObject{
        {"display_name", Json::Value(std::string(displayName))},
        {"website_url", Json::Value(std::string(websiteUrl))},
        {"logo_url", Json::Value(std::string(logoUrl))},
        // Json::Value's map constructor keeps every value a JSON STRING.
        // SqlUtil::KeyValueTableToJson would be the reflex here, but it promotes
        // integer-looking strings to numbers — turning a browser title of "2026"
        // into something the SPA has to re-stringify. Branding copy is text.
        {"content", Json::Value(content)},
        {"theme", Json::Value(theme)},
        // Tenant Theming Phase 4B — what the boot initializer needs to LOAD the
        // tenant's fonts, as opposed to `theme`'s --font-* roles which say which
        // family does which job.
        {"fonts", Json::Value(Json::JsonObject{
            {"preconnects", Json::Value(preconnects)},
            {"stylesheets", Json::Value(stylesheets)},
            {"faces", Json::Value(faces)},
        })},
        // Whatever the app registered (Branding::RegisterSiteInfoBlock).
        // Always present, even when empty — a client should not have to tell
        // "this app contributes nothing" apart from "this server predates the
        // seam".
        {"app", Json::Value(appBlocks)},
    });
}

Json::Value GetSiteInfo(EndpointAuthHelper& endpointAuthHelper) {
    std::string displayName;
    std::string websiteUrl;
    std::string logoUrl;
    KeyValueTable content;
    KeyValueTable theme;
    Branding::SiteFontInventory fonts;
    Json::JsonObject appBlocks;
    endpointAuthHelper.GetTransactionProvider()->RunInTransaction(
        [&](Transaction& transaction) {
            Secrets::SecretsHelperPtr secrets =
                endpointAuthHelper.GetSecretsHelper();

            // Beta feedback 9.2 — every setting this answer uses, in ONE read.
            std::vector<std::string_view> keys = Mail::TenantBrandingSecretKeys();
            keys.push_back(Secrets::kSiteLogoUrl);
            for (std::string_view key : Branding::SiteContentSlotKeys()) {
                keys.push_back(key);
            }
            for (std::string_view key : Branding::SiteThemeTokenKeys()) {
                keys.push_back(key);
            }
            KeyValueTable stored = secrets->LookupSecrets(transaction, keys);

            Mail::TenantBranding branding = Mail::TenantBrandingFromStored(stored);
            displayName = branding.studioName;
            websiteUrl = branding.websiteUrl;
            logoUrl = stored[std::string(Secrets::kSiteLogoUrl)];
            content = Branding::SiteContentFromStored(stored);
            theme = Branding::SiteThemeFromStored(stored);

            // And every font row, in one more.
            Branding::SiteFontSnapshot fontSnapshot = Branding::LoadSiteFontSnapshot(
                endpointAuthHelper.GetDatabaseHelper(), transaction,
                "/api/site_font_face/");
            fonts = std::move(fontSnapshot.inventory);

            // D13: a --font-* role names a FAMILY; the stack it resolves to is
            // composed from that family's row, so the fallback is defined in
            // exactly one place. A role naming a family with no row keeps the
            // stylesheet's default rather than emitting a bare family name.
            for (const char* role : {"--font-body", "--font-heading",
                                     "--font-display"}) {
                auto it = theme.find(role);
                if (it == theme.end()) {
                    continue;
                }
                std::string stack = fontSnapshot.StackFor(it->second);
                if (stack.empty()) {
                    theme.erase(it);
                } else {
                    it->second = stack;
                }
            }

            // App-contributed blocks, in the same transaction so a block reads
            // a consistent snapshot with the branding above it.
            for (const Branding::SiteInfoBlock& block :
                     Branding::SiteInfoBlocks()) {
                appBlocks[block.name] = block.build(
                    transaction, endpointAuthHelper.GetDatabaseHelper());
            }
        });
    // Fall back to the tenants-row display name when the branding secret is blank
    // (e.g. a freshly provisioned tenant that hasn't set kMailSenderName yet).
    if (displayName.empty()) {
        displayName = endpointAuthHelper.GetTenantContext().displayName;
    }
    return BuildSiteInfoResponse(
        displayName, websiteUrl, logoUrl, content, theme, fonts, appBlocks);
}

Branding::CachedAnswer GetCachedSiteInfo(
    WebApp& webApp, EndpointAuthHelper& endpointAuthHelper, bool fresh) {
    const Tenancy::TenantContext& tenant = endpointAuthHelper.GetTenantContext();
    const std::string key =
        "site_info|" + tenant.siteKey + "|" + tenant.databaseName;
    Branding::SiteSettingsCache& cache = webApp.GetSiteSettingsCache();
    if (!fresh) {
        if (std::optional<Branding::CachedAnswer> kept = cache.Find(key)) {
            return *kept;
        }
    }
    // Read BEFORE building: a write that lands mid-build leaves this entry
    // already stale rather than marking an old answer fresh.
    const std::uint64_t generation = Secrets::SiteSettingsGeneration();
    Branding::CachedAnswer answer;
    answer.body = GetSiteInfo(endpointAuthHelper).ToString();
    answer.etag = Branding::MakeEtag(answer.body);
    cache.Store(key, generation, answer);
    return answer;
}

}  // namespace Endpoints
