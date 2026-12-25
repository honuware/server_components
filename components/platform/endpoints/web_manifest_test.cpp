#include "web_manifest.h"

#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <crow.h>

#include <boost/gil.hpp>
#include <boost/gil/extension/io/png.hpp>
#include <boost/iostreams/device/array.hpp>
#include <boost/iostreams/device/back_inserter.hpp>
#include <boost/iostreams/stream.hpp>

#include "business_logic/auth/server_config.h"
#include "business_logic/branding/site_settings_cache.h"
#include "business_logic/tenancy/tenant_header.h"
#include "db_schema/site_assets.h"
#include "endpoints/endpoint_test_helper.h"
#include "endpoints/web_app.h"
#include "sql_util/table_helpers/site_assets.h"
#include "test/src/util/database_test_helper.h"
#include "util/json_value.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"
#include "util/thread_pool.h"

namespace Endpoints {
namespace {

crow::response Get(
    EndpointTestHelper& endpointHelper,
    const std::string& url,
    const std::vector<std::pair<std::string, std::string>>& headers = {}) {
    crow::request req;
    req.method = crow::HTTPMethod::Get;
    req.url = url;
    for (const auto& [name, value] : headers) {
        req.add_header(name, value);
    }
    crow::response resp;
    endpointHelper.GetWebApp().GetApp().handle_full(req, resp);
    ThreadPool::GetInstance().Shutdown();
    return resp;
}

// A solid-colour PNG, made the way the app would receive one.
std::string MakePng(int width, int height, boost::gil::rgb8_pixel_t color) {
    boost::gil::rgb8_image_t image(width, height);
    boost::gil::fill_pixels(boost::gil::view(image), color);
    std::vector<char> bytes;
    boost::iostreams::back_insert_device<std::vector<char>> sink(bytes);
    boost::iostreams::stream<boost::iostreams::back_insert_device<std::vector<char>>> out(sink);
    boost::gil::write_view(out, boost::gil::const_view(image), boost::gil::png_tag());
    out.flush();
    return std::string(bytes.begin(), bytes.end());
}

boost::gil::rgb8_image_t ReadPng(const std::string& bytes) {
    boost::gil::rgb8_image_t image;
    boost::iostreams::array_source source(bytes.data(), bytes.size());
    boost::iostreams::stream<boost::iostreams::array_source> in(source);
    boost::gil::read_image(in, image, boost::gil::png_tag());
    return image;
}

void SetBranding(
    EndpointTestHelper& endpointHelper,
    const std::string& name,
    const std::string& headerColor,
    const std::string& backgroundColor) {
    endpointHelper.GetSecretsHelper()->AddSecretTest(Secrets::kMailSenderName, name);
    endpointHelper.GetSecretsHelper()->AddSecretTest("site_theme_inverse_surface", headerColor);
    endpointHelper.GetSecretsHelper()->AddSecretTest("site_theme_background", backgroundColor);
}

void SetLogo(
    EndpointTestHelper& endpointHelper,
    TestDatabaseUtil& testDb,
    Transaction& transaction,
    const std::string& assetName,
    const std::string& type,
    const std::string& bytes) {
    TableHelpers::SiteAssets assets(testDb.GetDatabaseHelper());
    assets.PutAsset(transaction, assetName, type, bytes);
    endpointHelper.GetSecretsHelper()->AddSecretTest(
        Secrets::kSiteLogoUrl, "/api/site_asset/" + assetName);
}

std::string StringOf(const Json::Value& object, const std::string& key) {
    const Json::Value* value = nullptr;
    if (!object.HasChild(key, &value) || !value->Is<std::string>()) {
        return "<missing>";
    }
    return value->Get<std::string>();
}

size_t IconCount(const Json::Value& manifest) {
    const Json::Value* icons = nullptr;
    if (!manifest.HasChild("icons", &icons)) {
        return 9999;
    }
    return icons->GetArray().size();
}

TEST(WebManifestEndpointTest, TheManifestNamesTheSiteAndTakesItsThemeColours) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ManifestFields", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        SetBranding(endpointHelper, "Studio Q Yoga", "#112233", "#FAF7F2");

        crow::response resp = Get(endpointHelper, "/manifest.webmanifest");
        ASSERT_EQ(resp.code, 200) << resp.body;
        EXPECT_EQ(resp.get_header_value("Content-Type"),
                  "application/manifest+json; charset=utf-8");
        EXPECT_EQ(resp.get_header_value("Cache-Control"), "public, max-age=3600");
        EXPECT_EQ(resp.get_header_value("Vary"), "X-Honuware-Site, Host");
        EXPECT_EQ(resp.get_header_value("Set-Cookie"), "");

        Json::Value manifest = Json::Value::FromText(resp.body);
        EXPECT_EQ(StringOf(manifest, "name"), "Studio Q Yoga");
        EXPECT_EQ(StringOf(manifest, "short_name"), "Studio");
        EXPECT_EQ(StringOf(manifest, "start_url"), "/");
        EXPECT_EQ(StringOf(manifest, "display"), "standalone");
        EXPECT_EQ(StringOf(manifest, "theme_color"), "#112233");
        EXPECT_EQ(StringOf(manifest, "background_color"), "#faf7f2");
        // No logo set, so nothing to make icons from.
        EXPECT_EQ(IconCount(manifest), 0u);
    });
    Auth::ServerConfig::Shutdown();
}

TEST(WebManifestEndpointTest, TwoSitesEachGetTheirOwnNameAndColours) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ManifestTwoSites", [&](Transaction& transaction) {
        // Two sites, as two servers' worth of settings: each helper keeps its
        // own site's secrets.
        EndpointTestHelper siteA(transaction, testDb);
        EndpointTestHelper siteB(transaction, testDb);
        SetBranding(siteA, "Sunrise Yoga", "#e8743b", "#fff8f0");
        SetBranding(siteB, "Moon Pilates", "#1b2a49", "#eef2fb");

        Json::Value a = Json::Value::FromText(Get(siteA, "/manifest.webmanifest").body);
        Json::Value b = Json::Value::FromText(Get(siteB, "/manifest.webmanifest").body);

        EXPECT_EQ(StringOf(a, "name"), "Sunrise Yoga");
        EXPECT_EQ(StringOf(a, "theme_color"), "#e8743b");
        EXPECT_EQ(StringOf(a, "background_color"), "#fff8f0");
        EXPECT_EQ(StringOf(b, "name"), "Moon Pilates");
        EXPECT_EQ(StringOf(b, "theme_color"), "#1b2a49");
        EXPECT_EQ(StringOf(b, "background_color"), "#eef2fb");
    });
    Auth::ServerConfig::Shutdown();
}

TEST(WebManifestEndpointTest, OneDatabaseTwoSiteKeysEachNamedFromItsOwnRow) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ManifestSiteHeader", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        EndpointTestHelper::ControlTenants tenants =
            endpointHelper.InstallControlModeTenants(transaction, "manifest-site-a", "manifest-site-b");
        // A blank studio name makes each site's name its own tenant row's.
        endpointHelper.GetSecretsHelper()->AddSecretTest(Secrets::kMailSenderName, "");

        const std::string header(Tenancy::kSiteHeaderName);
        Json::Value a = Json::Value::FromText(
            Get(endpointHelper, "/manifest.webmanifest", {{header, "manifest-site-a"}}).body);
        Json::Value b = Json::Value::FromText(
            Get(endpointHelper, "/manifest.webmanifest", {{header, "manifest-site-b"}}).body);
        EXPECT_EQ(StringOf(a, "name"), tenants.a.displayName);
        EXPECT_EQ(StringOf(b, "name"), tenants.b.displayName);
        EXPECT_NE(StringOf(a, "name"), StringOf(b, "name"));
    });
    Auth::ServerConfig::Shutdown();
}

TEST(WebManifestEndpointTest, APngLogoGivesTheManifestItsTwoIconsAndEachIsTheRightSize) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ManifestIcons", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        SetBranding(endpointHelper, "Studio Q", "#112233", "#ffffff");
        SetLogo(endpointHelper, testDb, transaction, "logo.png", "png",
                MakePng(300, 120, boost::gil::rgb8_pixel_t(200, 30, 30)));

        Json::Value manifest = Json::Value::FromText(
            Get(endpointHelper, "/manifest.webmanifest").body);
        const Json::Value* icons = nullptr;
        ASSERT_TRUE(manifest.HasChild("icons", &icons));
        ASSERT_EQ(icons->GetArray().size(), 2u);
        EXPECT_EQ(StringOf(icons->GetArray()[0], "src"), "/api/site_icon/192");
        EXPECT_EQ(StringOf(icons->GetArray()[1], "src"), "/api/site_icon/512");

        for (int size : {192, 512}) {
            crow::response icon = Get(endpointHelper, "/api/site_icon/" + std::to_string(size));
            ASSERT_EQ(icon.code, 200) << icon.body;
            EXPECT_EQ(icon.get_header_value("Content-Type"), "image/png");
            EXPECT_EQ(icon.get_header_value("Cache-Control"), "public, max-age=3600");
            EXPECT_EQ(icon.get_header_value("Vary"), "X-Honuware-Site, Host");
            EXPECT_EQ(icon.get_header_value("Set-Cookie"), "");

            boost::gil::rgb8_image_t image = ReadPng(icon.body);
            auto view = boost::gil::const_view(image);
            ASSERT_EQ(view.width(), size);
            ASSERT_EQ(view.height(), size);
            // A wide logo sits in the middle with the page background above and
            // below it, not stretched to fill the square.
            const auto centre = view(size / 2, size / 2);
            EXPECT_NEAR(static_cast<int>(centre[0]), 200, 3);
            EXPECT_NEAR(static_cast<int>(centre[1]), 30, 3);
            const auto top = view(size / 2, 2);
            EXPECT_NEAR(static_cast<int>(top[0]), 255, 3);
            EXPECT_NEAR(static_cast<int>(top[1]), 255, 3);
        }
    });
    Auth::ServerConfig::Shutdown();
}

TEST(WebManifestEndpointTest, ALaterRequestWithTheIconsETagIsNotModified) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ManifestIcon304", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        SetLogo(endpointHelper, testDb, transaction, "logo.png", "png",
                MakePng(64, 64, boost::gil::rgb8_pixel_t(10, 120, 60)));

        crow::response first = Get(endpointHelper, "/api/site_icon/192");
        ASSERT_EQ(first.code, 200);
        const std::string etag = first.get_header_value("ETag");
        ASSERT_FALSE(etag.empty());
        EXPECT_EQ(etag, Branding::MakeEtag(first.body));

        crow::response again = Get(endpointHelper, "/api/site_icon/192", {{"If-None-Match", etag}});
        EXPECT_EQ(again.code, 304);
        EXPECT_TRUE(again.body.empty());
        EXPECT_EQ(again.get_header_value("ETag"), etag);

        crow::response stale = Get(
            endpointHelper, "/api/site_icon/192", {{"If-None-Match", "\"0000000000000000\""}});
        EXPECT_EQ(stale.code, 200);
        EXPECT_EQ(stale.body, first.body);
    });
    Auth::ServerConfig::Shutdown();
}

TEST(WebManifestEndpointTest, ALogoReplacedInPlaceGivesANewIconNotTheCachedOne) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ManifestIconReplaced", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        SetLogo(endpointHelper, testDb, transaction, "logo.png", "png",
                MakePng(64, 64, boost::gil::rgb8_pixel_t(200, 0, 0)));

        crow::response red = Get(endpointHelper, "/api/site_icon/192");
        ASSERT_EQ(red.code, 200);
        // The same request again is the same icon, from the cache.
        EXPECT_EQ(Get(endpointHelper, "/api/site_icon/192").body, red.body);

        // A theme import replaces the asset under the same name.
        SetLogo(endpointHelper, testDb, transaction, "logo.png", "png",
                MakePng(64, 64, boost::gil::rgb8_pixel_t(0, 0, 200)));
        crow::response blue = Get(endpointHelper, "/api/site_icon/192");
        ASSERT_EQ(blue.code, 200);
        EXPECT_NE(blue.body, red.body);
        boost::gil::rgb8_image_t image = ReadPng(blue.body);
        const auto centre = boost::gil::const_view(image)(96, 96);
        EXPECT_NEAR(static_cast<int>(centre[0]), 0, 3);
        EXPECT_NEAR(static_cast<int>(centre[2]), 200, 3);
    });
    Auth::ServerConfig::Shutdown();
}

TEST(WebManifestEndpointTest, ALogoTheServerCantResizeLeavesTheManifestWithoutIcons) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ManifestNoIcons", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);

        // An SVG asset.
        SetLogo(endpointHelper, testDb, transaction, "logo.svg", "svg", "<svg xmlns='x'/>");
        EXPECT_EQ(IconCount(Json::Value::FromText(
                      Get(endpointHelper, "/manifest.webmanifest").body)), 0u);
        EXPECT_EQ(Get(endpointHelper, "/api/site_icon/192").code, 404);

        // A logo hosted somewhere else.
        endpointHelper.GetSecretsHelper()->AddSecretTest(
            Secrets::kSiteLogoUrl, "https://cdn.test/logo.png");
        EXPECT_EQ(IconCount(Json::Value::FromText(
                      Get(endpointHelper, "/manifest.webmanifest").body)), 0u);
        EXPECT_EQ(Get(endpointHelper, "/api/site_icon/512").code, 404);

        // A logo pointing at an asset that was deleted.
        endpointHelper.GetSecretsHelper()->AddSecretTest(
            Secrets::kSiteLogoUrl, "/api/site_asset/gone.png");
        EXPECT_EQ(IconCount(Json::Value::FromText(
                      Get(endpointHelper, "/manifest.webmanifest").body)), 0u);
        EXPECT_EQ(Get(endpointHelper, "/api/site_icon/512").code, 404);
    });
    Auth::ServerConfig::Shutdown();
}

TEST(WebManifestEndpointTest, OnlyTheSizesTheManifestNamesAreServed) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ManifestIconSizes", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        SetLogo(endpointHelper, testDb, transaction, "logo.png", "png",
                MakePng(64, 64, boost::gil::rgb8_pixel_t(10, 120, 60)));

        EXPECT_EQ(Get(endpointHelper, "/api/site_icon/192").code, 200);
        EXPECT_EQ(Get(endpointHelper, "/api/site_icon/512").code, 200);
        EXPECT_EQ(Get(endpointHelper, "/api/site_icon/180").code, 404);
        EXPECT_EQ(Get(endpointHelper, "/api/site_icon/0").code, 404);
        // Not a way to ask the server for an enormous image.
        EXPECT_EQ(Get(endpointHelper, "/api/site_icon/100000").code, 404);
    });
    Auth::ServerConfig::Shutdown();
}

TEST(WebManifestEndpointTest, AFileThatIsNotTheImageItsTypeSaysIsNoIconRatherThanAnError) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ManifestIconCorrupt", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        SetLogo(endpointHelper, testDb, transaction, "logo.png", "png", "not really a png");

        crow::response icon = Get(endpointHelper, "/api/site_icon/192");
        EXPECT_EQ(icon.code, 404) << icon.body;
    });
    Auth::ServerConfig::Shutdown();
}

// The manifest names icons only when the icon route will serve them: a PNG
// asset the server can't decode would otherwise be listed and 404, and Chrome
// then drops the manifest's icons and doesn't offer Install.
TEST(WebManifestEndpointTest, ALogoThatCantBeDecodedIsNotListedAsAnIcon) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ManifestUndecodableLogo", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        SetLogo(endpointHelper, testDb, transaction, "logo.png", "png", "not really a png");

        crow::response manifest = Get(endpointHelper, "/manifest.webmanifest");
        ASSERT_EQ(manifest.code, 200) << manifest.body;
        EXPECT_EQ(IconCount(Json::Value::FromText(manifest.body)), 0u);
        EXPECT_EQ(Get(endpointHelper, "/api/site_icon/192").code, 404);
        EXPECT_EQ(Get(endpointHelper, "/api/site_icon/512").code, 404);

        // Asking again answers the same, and a logo replaced by one that does
        // decode brings the icons back.
        EXPECT_EQ(IconCount(Json::Value::FromText(
                      Get(endpointHelper, "/manifest.webmanifest").body)), 0u);
        SetLogo(endpointHelper, testDb, transaction, "logo.png", "png",
                MakePng(64, 64, boost::gil::rgb8_pixel_t(10, 120, 60)));
        EXPECT_EQ(IconCount(Json::Value::FromText(
                      Get(endpointHelper, "/manifest.webmanifest").body)), 2u);
    });
    Auth::ServerConfig::Shutdown();
}

}  // namespace
}  // namespace Endpoints
