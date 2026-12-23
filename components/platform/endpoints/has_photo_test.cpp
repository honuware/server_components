#include "has_photo.h"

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
#include "endpoints/public_photo_tables.h"
#include "business_logic/images/image_helper.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"
#include "sql_util/table_helpers/photo_support_tables.h"
#include "sql_util/table_helpers/people.h"
#include "sql_util/table_helpers/role_assignments.h"
#include "sql_util/table_helpers/roles.h"
#include "test/src/util/database_test_helper.h"
#include "util/error_codes.h"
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
    const std::string& email,
    int64_t& outPersonId) {
    auto secrets = endpointHelper.GetSecretsHelper();
    secrets->AddSecret(transaction, Secrets::kAuthSessionMaxDuractioninMicros,
        std::to_string(15LL * 60LL * 1000000LL));

    Auth::PersonHelper personHelper(testDb.GetDatabaseHelper());
    Auth::PersonInfo info{ email, "Test", "User" };
    personHelper.CreateFullyValidatedUser(transaction, info, "Password123!");

    std::string sessionToken;
    ASSERT_TRUE(personHelper.CreateSessionToken(
        transaction, secrets, info.email, sessionToken));

    TableHelpers::People people(testDb.GetDatabaseHelper());
    KeyValueTable person = people.LookupPersonByEmail(transaction, email);
    outPersonId = std::stoll(person.at(std::string(DbSchema::kPeopleId)));

    auto cookieMgr = endpointHelper.GetCookieManagerTest();
    Auth::CookieProperties cp;
    cp.path = "/";
    cp.sameSite = Auth::CookieSameSitePolicy::None;
    cookieMgr->SetCookie("session_token", sessionToken, cp);
}

// GET /api/has_photo/<tableAndId>.
crow::response HasPhotoAt(EndpointTestHelper& endpointHelper, const std::string& tableAndId) {
    crow::request req;
    req.method = crow::HTTPMethod::Get;
    req.url = "/api/has_photo/" + tableAndId;
    crow::response resp;
    endpointHelper.GetWebApp().GetApp().handle_full(req, resp);
    return resp;
}

// Two people who aren't the caller, one with a photo and one without.
void AddTwoPeople(Transaction& transaction, TestDatabaseUtil& testDb,
                  int64_t& outWithPhoto, int64_t& outWithoutPhoto) {
    TableHelpers::People people(testDb.GetDatabaseHelper());
    outWithPhoto = people.AddPerson(transaction, "one@example.com", "Has", "Photo", "hash");
    outWithoutPhoto = people.AddPerson(transaction, "two@example.com", "No", "Photo", "hash");
    TableHelpers::PhotoSupportTables(testDb.GetDatabaseHelper())
        .AddPhotoSupportTable(transaction, "people");
    Images::ImageHelper(testDb.GetDatabaseHelper()).UploadAndAssociatePhoto(
        transaction, "people", outWithPhoto, MakeTestJpeg(64, 48), "jpeg");
}

TEST(HasPhotoTest, HasPhotoTrue) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("HasPhotoTrue", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);

        int64_t personId = 0;
        SetupLoggedInUser(transaction, testDb, endpointHelper,
            "user@example.com", personId);

        // Upload a photo
        TableHelpers::PhotoSupportTables pst(testDb.GetDatabaseHelper());
        pst.AddPhotoSupportTable(transaction, "people");

        Images::ImageHelper imageHelper(testDb.GetDatabaseHelper());
        auto jpeg = MakeTestJpeg(32, 32);
        imageHelper.UploadAndAssociatePhoto(
            transaction, "people", personId, jpeg, "jpeg");

        crow::request req;
        req.method = crow::HTTPMethod::GET;
        req.url = "/api/has_photo/people/" + std::to_string(personId);
        crow::response resp;
        endpointHelper.GetWebApp().GetApp().handle_full(req, resp);

        EXPECT_EQ(resp.code, 200);
        Json::Value body = Json::Value::FromText(resp.body);
        EXPECT_TRUE(body["has_photo"].Get<bool>());
        // Kept by a shared cache, it would tell the next person who asks.
        EXPECT_EQ(resp.get_header_value("Cache-Control"), "private, no-cache");
    });

    Auth::ServerConfig::Shutdown();
}

TEST(HasPhotoTest, HasPhotoFalse) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("HasPhotoFalse", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);

        int64_t personId = 0;
        SetupLoggedInUser(transaction, testDb, endpointHelper,
            "user@example.com", personId);

        crow::request req;
        req.method = crow::HTTPMethod::GET;
        req.url = "/api/has_photo/people/" + std::to_string(personId);
        crow::response resp;
        endpointHelper.GetWebApp().GetApp().handle_full(req, resp);

        EXPECT_EQ(resp.code, 200);
        Json::Value body = Json::Value::FromText(resp.body);
        EXPECT_FALSE(body["has_photo"].Get<bool>());
        EXPECT_EQ(resp.get_header_value("Cache-Control"), "private, no-cache");
    });

    Auth::ServerConfig::Shutdown();
}

TEST(HasPhotoTest, HasPhotoNotLoggedIn) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("HasPhotoNotLoggedIn", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);

        crow::request req;
        req.method = crow::HTTPMethod::GET;
        req.url = "/api/has_photo/people/1";
        crow::response resp;
        endpointHelper.GetWebApp().GetApp().handle_full(req, resp);

        EXPECT_EQ(resp.code, 401);
    });

    Auth::ServerConfig::Shutdown();
}

TEST(HasPhotoTest, SomeoneElsesRowIsRefusedTheSameWayWithAndWithoutAPhoto) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("OthersHasPhoto", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        int64_t personId = 0;
        SetupLoggedInUser(transaction, testDb, endpointHelper, "user@example.com", personId);
        int64_t withPhoto = 0;
        int64_t withoutPhoto = 0;
        AddTwoPeople(transaction, testDb, withPhoto, withoutPhoto);

        crow::response has = HasPhotoAt(endpointHelper, "people/" + std::to_string(withPhoto));
        EXPECT_EQ(has.code, 400);
        EXPECT_EQ(Json::Value::FromText(has.body)["type"].Get<std::string>(),
                  ErrorCodes::kValidationError);
        // Nobody has the last two ids; -1 is a signed-out session's.
        for (int64_t id : {withoutPhoto, withoutPhoto + 1000, int64_t{-1}}) {
            crow::response other = HasPhotoAt(endpointHelper, "people/" + std::to_string(id));
            EXPECT_EQ(other.code, has.code) << id;
            EXPECT_EQ(other.body, has.body) << id;
        }
        // The same words as asking for the photo itself.
        crow::request photoReq;
        photoReq.method = crow::HTTPMethod::Get;
        photoReq.url = "/api/get_photo/people/" + std::to_string(withPhoto);
        crow::response photo;
        endpointHelper.GetWebApp().GetApp().handle_full(photoReq, photo);
        EXPECT_EQ(photo.code, has.code);
        EXPECT_EQ(photo.body, has.body);
    });
    Auth::ServerConfig::Shutdown();
}

TEST(HasPhotoTest, AnAdminAsksAboutAnyone) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AdminHasPhoto", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        int64_t adminId = 0;
        SetupLoggedInUser(transaction, testDb, endpointHelper, "user@example.com", adminId);
        TableHelpers::RoleAssignments(testDb.GetDatabaseHelper()).AddRoleAssignment(
            transaction, adminId,
            TableHelpers::Roles(testDb.GetDatabaseHelper()).AddRole(
                transaction, std::string(DbSchema::kRoleNameAdmin), "Administrator"));
        endpointHelper.AddAdminTopLevelTable(transaction, DbSchema::kPeopleTable);
        int64_t withPhoto = 0;
        int64_t withoutPhoto = 0;
        AddTwoPeople(transaction, testDb, withPhoto, withoutPhoto);

        crow::response has = HasPhotoAt(endpointHelper, "people/" + std::to_string(withPhoto));
        ASSERT_EQ(has.code, 200) << has.body;
        EXPECT_TRUE(Json::Value::FromText(has.body)["has_photo"].Get<bool>());
        EXPECT_EQ(has.get_header_value("Cache-Control"), "private, no-cache");
        crow::response hasNot =
            HasPhotoAt(endpointHelper, "people/" + std::to_string(withoutPhoto));
        ASSERT_EQ(hasNot.code, 200) << hasNot.body;
        EXPECT_FALSE(Json::Value::FromText(hasNot.body)["has_photo"].Get<bool>());
    });
    Auth::ServerConfig::Shutdown();
}

// An app that lists `people` as public shows everybody those photos anyway; a
// row its rule keeps private is refused as if the table weren't listed.
TEST(HasPhotoTest, ARowTheAppListsAsPublicStillAnswers) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PublicHasPhoto", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        int64_t personId = 0;
        SetupLoggedInUser(transaction, testDb, endpointHelper, "user@example.com", personId);
        int64_t withPhoto = 0;
        int64_t withoutPhoto = 0;
        AddTwoPeople(transaction, testDb, withPhoto, withoutPhoto);
        PublicPhotoTables publicPhotoTables{ { std::string(DbSchema::kPeopleTable) } };
        publicPhotoTables.isRowPublic = [withPhoto](const DatabaseHelper&, Transaction&,
                                                    std::string_view, int64_t id) {
            return id == withPhoto;
        };
        endpointHelper.GetWebApp().SetService<PublicPhotoTables>(
            std::make_shared<PublicPhotoTables>(std::move(publicPhotoTables)));

        crow::response listed = HasPhotoAt(endpointHelper, "people/" + std::to_string(withPhoto));
        ASSERT_EQ(listed.code, 200) << listed.body;
        EXPECT_TRUE(Json::Value::FromText(listed.body)["has_photo"].Get<bool>());
        EXPECT_EQ(
            HasPhotoAt(endpointHelper, "people/" + std::to_string(withoutPhoto)).code, 400);
    });
    Auth::ServerConfig::Shutdown();
}

// The rule is about people: a management page's question about another table's
// row is answered as it always was.
TEST(HasPhotoTest, AnotherTablesRowStillAnswers) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("OtherTableHasPhoto", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        int64_t personId = 0;
        SetupLoggedInUser(transaction, testDb, endpointHelper, "user@example.com", personId);
        crow::response resp = HasPhotoAt(endpointHelper, "roles/1");
        ASSERT_EQ(resp.code, 200) << resp.body;
        EXPECT_FALSE(Json::Value::FromText(resp.body)["has_photo"].Get<bool>());
    });
    Auth::ServerConfig::Shutdown();
}

}  // namespace
}  // namespace Endpoints
