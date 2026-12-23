#include "upload_user_photo.h"

#include <gtest/gtest.h>

#include <boost/gil.hpp>
#include <boost/gil/extension/io/jpeg.hpp>
#include <boost/iostreams/device/back_inserter.hpp>
#include <boost/iostreams/stream.hpp>

#include "endpoints/endpoint_test_helper.h"
#include "endpoints/web_app.h"
#include "business_logic/auth/person.h"
#include "business_logic/images/image_helper.h"
#include "business_logic/auth/server_config.h"
#include "business_logic/auth/cookie_manager_test_util.h"
#include "db_schema/people.h"
#include "util/image_resize_test_util.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"
#include "sql_util/table_helpers/photo_support_tables.h"
#include "sql_util/table_helpers/people.h"
#include "test/src/util/database_test_helper.h"
#include "util/json_value.h"

namespace Endpoints {
namespace {

using VectorSink = boost::iostreams::back_insert_device<std::vector<char>>;
using VectorStream = boost::iostreams::stream<VectorSink>;

std::vector<char> MakeTestJpeg(int width, int height) {
    boost::gil::rgb8_image_t img(width, height);
    auto view = boost::gil::view(img);
    boost::gil::rgb8_pixel_t blue(0, 0, 255);
    for (int y = 0; y < view.height(); ++y) {
        auto iter = view.row_begin(y);
        for (int x = 0; x < view.width(); ++x) {
            iter[x] = blue;
        }
    }
    std::vector<char> result;
    VectorSink sink(result);
    VectorStream stream(sink);
    boost::gil::write_view(stream, boost::gil::const_view(img),
                           boost::gil::jpeg_tag());
    return result;
}

void SetupLoggedInUser(
    Transaction& transaction,
    TestDatabaseUtil& testDb,
    EndpointTestHelper& endpointHelper,
    int64_t& outPersonId) {
    auto secrets = endpointHelper.GetSecretsHelper();
    secrets->AddSecret(transaction, Secrets::kAuthSessionMaxDuractioninMicros,
        std::to_string(15LL * 60LL * 1000000LL));

    Auth::PersonHelper personHelper(testDb.GetDatabaseHelper());
    Auth::PersonInfo info{ "user@example.com", "Test", "User" };
    personHelper.CreateFullyValidatedUser(transaction, info, "Password123!");

    std::string sessionToken;
    ASSERT_TRUE(personHelper.CreateSessionToken(
        transaction, secrets, info.email, sessionToken));

    TableHelpers::People people(testDb.GetDatabaseHelper());
    KeyValueTable person = people.LookupPersonByEmail(transaction, info.email);
    outPersonId = std::stoll(person.at(std::string(DbSchema::kPeopleId)));

    auto cookieMgr = endpointHelper.GetCookieManagerTest();
    Auth::CookieProperties cp;
    cp.path = "/";
    cp.sameSite = Auth::CookieSameSitePolicy::None;
    cookieMgr->SetCookie("session_token", sessionToken, cp);
}

TEST(UploadUserPhotoTest, UploadUserPhotoSuccess) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("UploadUserPhotoSuccess", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);

        int64_t personId = 0;
        SetupLoggedInUser(transaction, testDb, endpointHelper, personId);

        TableHelpers::PhotoSupportTables pst(testDb.GetDatabaseHelper());
        pst.AddPhotoSupportTable(transaction, "people");

        auto jpeg = MakeTestJpeg(64, 48);

        crow::request req;
        req.method = crow::HTTPMethod::POST;
        req.url = "/api/upload_user_photo/jpeg";
        req.body.assign(jpeg.begin(), jpeg.end());
        crow::response resp;
        endpointHelper.GetWebApp().GetApp().handle_full(req, resp);

        EXPECT_EQ(resp.code, 200);

        Json::Value body = Json::Value::FromText(resp.body);
        EXPECT_TRUE(body.HasChild("source_photo_id", nullptr));
        EXPECT_EQ(body["type"].Get<std::string>(), "jpeg");
    });

    Auth::ServerConfig::Shutdown();
}

// The upload is a few dozen bytes, far under the size limit in bytes, and says
// it is 20000 x 20000 pixels.
TEST(UploadUserPhotoTest, UploadUserPhotoOfTooManyPixelsIsRefused) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("UploadUserPhotoTooManyPixels", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);

        int64_t personId = 0;
        SetupLoggedInUser(transaction, testDb, endpointHelper, personId);

        TableHelpers::PhotoSupportTables pst(testDb.GetDatabaseHelper());
        pst.AddPhotoSupportTable(transaction, "people");

        const auto png = ImageResize::Test::MakePngWithoutPixels(20000, 20000);

        crow::request req;
        req.method = crow::HTTPMethod::Post;
        req.url = "/api/upload_user_photo/png";
        req.body.assign(png.begin(), png.end());
        crow::response resp;
        endpointHelper.GetWebApp().GetApp().handle_full(req, resp);

        EXPECT_EQ(resp.code, 400);
        EXPECT_NE(resp.body.find("This image is too large: 20000 by 20000 pixels."),
                  std::string::npos)
            << resp.body;
        Images::ImageHelper imageHelper(testDb.GetDatabaseHelper());
        EXPECT_FALSE(imageHelper.HasPhoto(transaction, "people", personId));
    });

    Auth::ServerConfig::Shutdown();
}

TEST(UploadUserPhotoTest, UploadUserPhotoOfAJpegOverLibjpegsLargestSideIsRefused) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("UploadUserPhotoJpegSide", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);

        int64_t personId = 0;
        SetupLoggedInUser(transaction, testDb, endpointHelper, personId);

        TableHelpers::PhotoSupportTables pst(testDb.GetDatabaseHelper());
        pst.AddPhotoSupportTable(transaction, "people");

        const auto jpeg = ImageResize::Test::MakeJpegWithoutPixels(65535, 65535);

        crow::request req;
        req.method = crow::HTTPMethod::Post;
        req.url = "/api/upload_user_photo/jpeg";
        req.body.assign(jpeg.begin(), jpeg.end());
        crow::response resp;
        endpointHelper.GetWebApp().GetApp().handle_full(req, resp);

        EXPECT_EQ(resp.code, 400);
        EXPECT_NE(resp.body.find("This image is too large: 65535 by 65535 pixels."),
                  std::string::npos)
            << resp.body;
        Images::ImageHelper imageHelper(testDb.GetDatabaseHelper());
        EXPECT_FALSE(imageHelper.HasPhoto(transaction, "people", personId));
    });

    Auth::ServerConfig::Shutdown();
}

TEST(UploadUserPhotoTest, UploadUserPhotoOfAProgressiveJpegOverTheMemoryLimitIsRefused) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("UploadUserPhotoProgressive", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);

        int64_t personId = 0;
        SetupLoggedInUser(transaction, testDb, endpointHelper, personId);

        TableHelpers::PhotoSupportTables pst(testDb.GetDatabaseHelper());
        pst.AddPhotoSupportTable(transaction, "people");

        const auto jpeg = ImageResize::Test::MakeJpegWithoutPixels(
            8060, 8060, ImageResize::Test::JpegScans::kProgressive);

        crow::request req;
        req.method = crow::HTTPMethod::Post;
        req.url = "/api/upload_user_photo/jpeg";
        req.body.assign(jpeg.begin(), jpeg.end());
        crow::response resp;
        endpointHelper.GetWebApp().GetApp().handle_full(req, resp);

        EXPECT_EQ(resp.code, 400);
        EXPECT_NE(resp.body.find("This image is too large: 8060 by 8060 pixels."),
                  std::string::npos)
            << resp.body;
        Images::ImageHelper imageHelper(testDb.GetDatabaseHelper());
        EXPECT_FALSE(imageHelper.HasPhoto(transaction, "people", personId));
    });

    Auth::ServerConfig::Shutdown();
}

TEST(UploadUserPhotoTest, UploadUserPhotoNotLoggedIn) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("UploadUserPhotoNotLoggedIn", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);

        auto jpeg = MakeTestJpeg(32, 32);

        crow::request req;
        req.method = crow::HTTPMethod::POST;
        req.url = "/api/upload_user_photo/jpeg";
        req.body.assign(jpeg.begin(), jpeg.end());
        crow::response resp;
        endpointHelper.GetWebApp().GetApp().handle_full(req, resp);

        EXPECT_EQ(resp.code, 401);
    });

    Auth::ServerConfig::Shutdown();
}

}  // namespace
}  // namespace Endpoints
