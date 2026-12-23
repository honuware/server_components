#include "get_photo.h"

#include <gtest/gtest.h>

#include <boost/gil.hpp>
#include <boost/gil/extension/io/jpeg.hpp>
#include <boost/iostreams/device/back_inserter.hpp>
#include <boost/iostreams/stream.hpp>

#include "endpoints/endpoint_test_helper.h"
#include "endpoints/web_app.h"
#include "business_logic/auth/person.h"
#include "business_logic/auth/server_config.h"
#include "business_logic/auth/cookie_manager_test_util.h"
#include "db_schema/people.h"
#include "db_schema/roles.h"
#include "business_logic/images/image_helper.h"
#include "util/error_codes.h"
#include "util/json_value.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"
#include "sql_util/table_helpers/photo_support_tables.h"
#include "sql_util/table_helpers/people.h"
#include "sql_util/table_helpers/role_assignments.h"
#include "sql_util/table_helpers/roles.h"
#include "test/src/util/database_test_helper.h"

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
    int64_t& outPersonId,
    bool makeAdmin = true) {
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

    // Phase 3.7 of the security review: get_photo / get_scaled_photo now
    // require IsTableAllowed in addition to IsLoggedIn. Tests that use
    // the people table need the admin role + people in
    // admin_top_level_tables for the IsTableAllowed check to pass.
    if (makeAdmin) {
        TableHelpers::Roles roles(testDb.GetDatabaseHelper());
        int64_t adminRoleId = roles.AddRole(
            transaction, std::string(DbSchema::kRoleNameAdmin), "Administrator");
        TableHelpers::RoleAssignments ra(testDb.GetDatabaseHelper());
        ra.AddRoleAssignment(transaction, outPersonId, adminRoleId);
        endpointHelper.AddAdminTopLevelTable(
            transaction, DbSchema::kPeopleTable);
    }

    auto cookieMgr = endpointHelper.GetCookieManagerTest();
    Auth::CookieProperties cp;
    cp.path = "/";
    cp.sameSite = Auth::CookieSameSitePolicy::None;
    cookieMgr->SetCookie("session_token", sessionToken, cp);
}

// GET /api/get_photo/<tableAndId>.
crow::response GetPhotoAt(EndpointTestHelper& endpointHelper, const std::string& tableAndId) {
    crow::request req;
    req.method = crow::HTTPMethod::Get;
    req.url = "/api/get_photo/" + tableAndId;
    crow::response resp;
    endpointHelper.GetWebApp().GetApp().handle_full(req, resp);
    return resp;
}

TEST(GetPhotoTest, GetPhotoSuccess) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("GetPhotoSuccess", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);

        int64_t personId = 0;
        SetupLoggedInUser(transaction, testDb, endpointHelper, personId);

        // Upload a photo first
        TableHelpers::PhotoSupportTables pst(testDb.GetDatabaseHelper());
        pst.AddPhotoSupportTable(transaction, "people");

        Images::ImageHelper imageHelper(testDb.GetDatabaseHelper());
        auto jpeg = MakeTestJpeg(64, 48);
        imageHelper.UploadAndAssociatePhoto(
            transaction, "people", personId, jpeg, "jpeg");

        crow::request req;
        req.method = crow::HTTPMethod::GET;
        req.url = "/api/get_photo/people/" + std::to_string(personId);
        crow::response resp;
        endpointHelper.GetWebApp().GetApp().handle_full(req, resp);

        EXPECT_EQ(resp.code, 200);
        EXPECT_EQ(resp.get_header_value("Content-Type"), "image/jpeg");
        // `private` because this endpoint is authenticated for every table it
        // serves — a shared cache must never store a permission-gated image.
        // `no-cache` so a replaced photo shows up immediately instead of after
        // the day-long max-age this used to send.
        EXPECT_EQ(resp.get_header_value("Cache-Control"), "private, no-cache");
        EXPECT_FALSE(resp.get_header_value("ETag").empty());
        EXPECT_FALSE(resp.body.empty());
    });

    Auth::ServerConfig::Shutdown();
}

// The point of the ETag: a repeat view costs a 304 with no body rather than
// the whole image again.
TEST(GetPhotoTest, GetPhotoRevalidatesWithIfNoneMatch) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("GetPhotoRevalidates", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);

        int64_t personId = 0;
        SetupLoggedInUser(transaction, testDb, endpointHelper, personId);

        TableHelpers::PhotoSupportTables pst(testDb.GetDatabaseHelper());
        pst.AddPhotoSupportTable(transaction, "people");
        Images::ImageHelper imageHelper(testDb.GetDatabaseHelper());
        imageHelper.UploadAndAssociatePhoto(
            transaction, "people", personId, MakeTestJpeg(64, 48), "jpeg");

        const std::string url =
            "/api/get_photo/people/" + std::to_string(personId);

        crow::request first;
        first.method = crow::HTTPMethod::GET;
        first.url = url;
        crow::response firstResp;
        endpointHelper.GetWebApp().GetApp().handle_full(first, firstResp);
        ASSERT_EQ(firstResp.code, 200);
        const std::string etag = firstResp.get_header_value("ETag");
        ASSERT_FALSE(etag.empty());

        // Same ETag back → 304, no body.
        crow::request second;
        second.method = crow::HTTPMethod::GET;
        second.url = url;
        second.add_header("If-None-Match", etag);
        crow::response secondResp;
        endpointHelper.GetWebApp().GetApp().handle_full(second, secondResp);
        EXPECT_EQ(secondResp.code, 304);
        EXPECT_TRUE(secondResp.body.empty());

        // A DIFFERENT ETag (the state after someone replaces the image) must
        // still deliver the bytes — otherwise revalidation would pin the stale
        // copy forever, which is the bug this whole change is about.
        crow::request stale;
        stale.method = crow::HTTPMethod::GET;
        stale.url = url;
        stale.add_header("If-None-Match", "\"0\"");
        crow::response staleResp;
        endpointHelper.GetWebApp().GetApp().handle_full(stale, staleResp);
        EXPECT_EQ(staleResp.code, 200);
        EXPECT_FALSE(staleResp.body.empty());
    });

    Auth::ServerConfig::Shutdown();
}

TEST(GetPhotoTest, GetPhotoNotFound) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("GetPhotoNotFound", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);

        int64_t personId = 0;
        SetupLoggedInUser(transaction, testDb, endpointHelper, personId);

        crow::request req;
        req.method = crow::HTTPMethod::GET;
        req.url = "/api/get_photo/people/" + std::to_string(personId);
        crow::response resp;
        endpointHelper.GetWebApp().GetApp().handle_full(req, resp);

        EXPECT_EQ(resp.code, 404);
    });

    Auth::ServerConfig::Shutdown();
}

TEST(GetPhotoTest, GetPhotoNotLoggedIn) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("GetPhotoNotLoggedIn", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);

        crow::request req;
        req.method = crow::HTTPMethod::GET;
        req.url = "/api/get_photo/people/1";
        crow::response resp;
        endpointHelper.GetWebApp().GetApp().handle_full(req, resp);

        EXPECT_EQ(resp.code, 401);
    });

    Auth::ServerConfig::Shutdown();
}

// Phase 3.7 of the security review: a logged-in user without read
// access to the requested table must be rejected with the same error
// the generic CRUD endpoints use, NOT silently served the photo.
TEST(GetPhotoTest, GetPhotoForbiddenTable) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("GetPhotoForbiddenTable",
        [&](Transaction& transaction) {
            EndpointTestHelper endpointHelper(transaction, testDb);

            int64_t personId = 0;
            // Logged in but NOT an admin — no people allow-list entry.
            SetupLoggedInUser(
                transaction, testDb, endpointHelper, personId,
                /*makeAdmin=*/false);

            // Another table, even at the caller's own id: only a `people` row
            // can be a person's own.
            crow::response resp = GetPhotoAt(
                endpointHelper, "roles/" + std::to_string(personId));

            EXPECT_EQ(resp.code, 400);
            Json::Value body = Json::Value::FromText(resp.body);
            EXPECT_EQ(body["type"].Get<std::string>(),
                ErrorCodes::kValidationError);
        });

    Auth::ServerConfig::Shutdown();
}

TEST(GetPhotoTest, ASignedInPersonReadsTheirOwnPhoto) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("OwnPhoto", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        int64_t personId = 0;
        SetupLoggedInUser(transaction, testDb, endpointHelper, personId, /*makeAdmin=*/false);
        const std::string own = "people/" + std::to_string(personId);

        // None yet: what an admin gets for a row with no photo.
        crow::response none = GetPhotoAt(endpointHelper, own);
        EXPECT_EQ(none.code, 404);
        // Kept by a shared cache, it would tell the next person who asks.
        EXPECT_EQ(none.get_header_value("Cache-Control"), "private, no-cache");

        TableHelpers::PhotoSupportTables(testDb.GetDatabaseHelper())
            .AddPhotoSupportTable(transaction, "people");
        Images::ImageHelper(testDb.GetDatabaseHelper()).UploadAndAssociatePhoto(
            transaction, "people", personId, MakeTestJpeg(64, 48), "jpeg");
        crow::response resp = GetPhotoAt(endpointHelper, own);
        EXPECT_EQ(resp.code, 200) << resp.body;
        EXPECT_FALSE(resp.body.empty());
        EXPECT_EQ(resp.get_header_value("Cache-Control"), "private, no-cache");
    });
    Auth::ServerConfig::Shutdown();
}

TEST(GetPhotoTest, SomeoneElsesPhotoIsRefusedTheSameWayWithAndWithoutOne) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("OthersPhoto", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        int64_t personId = 0;
        SetupLoggedInUser(transaction, testDb, endpointHelper, personId, /*makeAdmin=*/false);
        TableHelpers::People people(testDb.GetDatabaseHelper());
        const int64_t withPhoto =
            people.AddPerson(transaction, "one@example.com", "Has", "Photo", "hash");
        const int64_t withoutPhoto =
            people.AddPerson(transaction, "two@example.com", "No", "Photo", "hash");
        TableHelpers::PhotoSupportTables(testDb.GetDatabaseHelper())
            .AddPhotoSupportTable(transaction, "people");
        Images::ImageHelper(testDb.GetDatabaseHelper()).UploadAndAssociatePhoto(
            transaction, "people", withPhoto, MakeTestJpeg(64, 48), "jpeg");

        crow::response has =
            GetPhotoAt(endpointHelper, "people/" + std::to_string(withPhoto));
        crow::response hasNot =
            GetPhotoAt(endpointHelper, "people/" + std::to_string(withoutPhoto));
        EXPECT_EQ(has.code, 400);
        EXPECT_EQ(Json::Value::FromText(has.body)["type"].Get<std::string>(),
                  ErrorCodes::kValidationError);
        EXPECT_EQ(hasNot.code, has.code);
        EXPECT_EQ(hasNot.body, has.body);
    });
    Auth::ServerConfig::Shutdown();
}

TEST(GetPhotoTest, AnAdminReadsSomeoneElsesPhoto) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AdminReadsPhoto", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        int64_t adminId = 0;
        SetupLoggedInUser(transaction, testDb, endpointHelper, adminId);
        const int64_t otherId = TableHelpers::People(testDb.GetDatabaseHelper())
            .AddPerson(transaction, "one@example.com", "Has", "Photo", "hash");
        TableHelpers::PhotoSupportTables(testDb.GetDatabaseHelper())
            .AddPhotoSupportTable(transaction, "people");
        Images::ImageHelper(testDb.GetDatabaseHelper()).UploadAndAssociatePhoto(
            transaction, "people", otherId, MakeTestJpeg(64, 48), "jpeg");
        EXPECT_EQ(GetPhotoAt(endpointHelper, "people/" + std::to_string(otherId)).code, 200);
    });
    Auth::ServerConfig::Shutdown();
}

TEST(GetPhotoTest, ARowIdThatIsNotAPersonsIsRefused) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("BadPhotoId", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        // Signed out, whose session has the person id -1.
        EXPECT_NE(GetPhotoAt(endpointHelper, "people/-1").code, 200);
        int64_t personId = 0;
        SetupLoggedInUser(transaction, testDb, endpointHelper, personId, /*makeAdmin=*/false);
        for (const char* id : {"abc", "-1", "0", "9223372036854775807", "99999999999999999999",
                               "-99999999999999999999", "1;2", "1e3"}) {
            crow::response resp;
            EXPECT_NO_THROW(resp = GetPhotoAt(endpointHelper, std::string("people/") + id)) << id;
            // Refused by the rule, or no such address; never the 500 of an exception.
            EXPECT_TRUE(resp.code == 400 || resp.code == 404) << id << " " << resp.code;
        }
    });
    Auth::ServerConfig::Shutdown();
}

}  // namespace
}  // namespace Endpoints
