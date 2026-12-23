#include "get_scaled_photo.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <boost/gil.hpp>
#include <boost/gil/extension/io/jpeg.hpp>
#include <boost/iostreams/device/back_inserter.hpp>
#include <boost/iostreams/stream.hpp>

#include "endpoints/endpoint_test_helper.h"
#include "endpoints/public_photo_tables.h"
#include "endpoints/web_app.h"
#include "business_logic/auth/cookie_manager_test_util.h"
#include "business_logic/auth/person.h"
#include "business_logic/auth/server_config.h"
#include "business_logic/images/image_helper.h"
#include "db_schema/people.h"
#include "db_schema/roles.h"
#include "sql_util/table_helpers/people.h"
#include "sql_util/table_helpers/photo_support_tables.h"
#include "sql_util/table_helpers/role_assignments.h"
#include "sql_util/table_helpers/roles.h"
#include "test/src/util/database_test_helper.h"
#include "util/error_codes.h"
#include "util/json_value.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"

// H15 — the per-row rule on PublicPhotoTables. A listed table serves every row to
// signed-out visitors unless the app's rule refuses the row; a refused row takes
// the signed-in path (login + IsTableAllowed, private cache headers). `people`
// stands in for an app table: the rule decides by row id.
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
    stream.flush();
    return result;
}

// A person row with a photo; returns its id.
int64_t AddPersonWithPhoto(
    Transaction& transaction, TestDatabaseUtil& testDb, const std::string& email) {
    TableHelpers::People people(testDb.GetDatabaseHelper());
    int64_t personId = people.AddPerson(transaction, email, "Test", "Person", "hash");
    TableHelpers::PhotoSupportTables photoSupportTables(testDb.GetDatabaseHelper());
    if (!photoSupportTables.IsPhotoSupportedForTable(transaction, DbSchema::kPeopleTable)) {
        photoSupportTables.AddPhotoSupportTable(transaction, std::string(DbSchema::kPeopleTable));
    }
    Images::ImageHelper(testDb.GetDatabaseHelper()).UploadAndAssociatePhoto(
        transaction, std::string(DbSchema::kPeopleTable), personId,
        MakeTestJpeg(64, 48), "jpeg");
    return personId;
}

// Lists `people` as public; with `publicId` set, the rule accepts only that row.
// Every call the rule receives lands in `calls`.
void ListPeople(EndpointTestHelper& endpointHelper,
                std::optional<int64_t> publicId,
                std::vector<std::pair<std::string, int64_t>>* calls = nullptr) {
    PublicPhotoTables publicPhotoTables{ { std::string(DbSchema::kPeopleTable) } };
    if (publicId) {
        publicPhotoTables.isRowPublic =
            [publicId, calls](const DatabaseHelper&, Transaction&,
                              std::string_view tableName, int64_t tableItemId) {
                if (calls) calls->emplace_back(std::string(tableName), tableItemId);
                return tableItemId == *publicId;
            };
    }
    endpointHelper.GetWebApp().SetService<PublicPhotoTables>(
        std::make_shared<PublicPhotoTables>(std::move(publicPhotoTables)));
}

// Signs a user in through the test cookie jar.
void SignIn(Transaction& transaction, TestDatabaseUtil& testDb,
            EndpointTestHelper& endpointHelper) {
    auto secrets = endpointHelper.GetSecretsHelper();
    secrets->AddSecret(transaction, Secrets::kAuthSessionMaxDuractioninMicros,
        std::to_string(15LL * 60LL * 1000000LL));
    Auth::PersonHelper personHelper(testDb.GetDatabaseHelper());
    Auth::PersonInfo info{ "reader@example.com", "Test", "Reader" };
    personHelper.CreateFullyValidatedUser(transaction, info, "Password123!");
    std::string sessionToken;
    ASSERT_TRUE(personHelper.CreateSessionToken(
        transaction, secrets, info.email, sessionToken));
    Auth::CookieProperties cp;
    cp.path = "/";
    cp.sameSite = Auth::CookieSameSitePolicy::None;
    endpointHelper.GetCookieManagerTest()->SetCookie("session_token", sessionToken, cp);
}

crow::response GetPersonPhoto(EndpointTestHelper& endpointHelper, int64_t personId) {
    crow::request req;
    req.method = crow::HTTPMethod::GET;
    req.url = "/api/get_scaled_photo/people/" + std::to_string(personId) + "/32/24";
    crow::response resp;
    endpointHelper.GetWebApp().GetApp().handle_full(req, resp);
    return resp;
}

TEST(GetScaledPhotoTest, ListedTableWithoutARuleServesEveryRow) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ListedTableWithoutARuleServesEveryRow", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        int64_t personId = AddPersonWithPhoto(transaction, testDb, "one@example.com");
        ListPeople(endpointHelper, std::nullopt);

        crow::response resp = GetPersonPhoto(endpointHelper, personId);
        EXPECT_EQ(resp.code, 200) << resp.body;
        EXPECT_EQ(resp.get_header_value("Content-Type"), "image/jpeg");
        EXPECT_EQ(resp.get_header_value("Cache-Control"), "public, no-cache");
    });
    Auth::ServerConfig::Shutdown();
}

TEST(GetScaledPhotoTest, RowTheRuleAcceptsServesToSignedOutVisitors) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RowTheRuleAcceptsServesToSignedOutVisitors", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        int64_t personId = AddPersonWithPhoto(transaction, testDb, "one@example.com");
        std::vector<std::pair<std::string, int64_t>> calls;
        ListPeople(endpointHelper, personId, &calls);

        crow::response resp = GetPersonPhoto(endpointHelper, personId);
        EXPECT_EQ(resp.code, 200) << resp.body;
        EXPECT_EQ(resp.get_header_value("Cache-Control"), "public, no-cache");
        ASSERT_EQ(calls.size(), 1u);
        EXPECT_EQ(calls[0].first, DbSchema::kPeopleTable);
        EXPECT_EQ(calls[0].second, personId);
    });
    Auth::ServerConfig::Shutdown();
}

TEST(GetScaledPhotoTest, RowTheRuleRefusesNeedsALogin) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RowTheRuleRefusesNeedsALogin", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        int64_t publicId = AddPersonWithPhoto(transaction, testDb, "one@example.com");
        int64_t privateId = AddPersonWithPhoto(transaction, testDb, "two@example.com");
        ListPeople(endpointHelper, publicId);

        EXPECT_EQ(GetPersonPhoto(endpointHelper, privateId).code, 401);
        EXPECT_EQ(GetPersonPhoto(endpointHelper, publicId).code, 200);
    });
    Auth::ServerConfig::Shutdown();
}

// The refused row still serves to a signed-in reader of the table, but never
// with headers that let the edge cache keep it.
TEST(GetScaledPhotoTest, RowTheRuleRefusesServesPrivatelyToAReader) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RowTheRuleRefusesServesPrivatelyToAReader", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        int64_t publicId = AddPersonWithPhoto(transaction, testDb, "one@example.com");
        int64_t privateId = AddPersonWithPhoto(transaction, testDb, "two@example.com");
        ListPeople(endpointHelper, publicId);
        SignIn(transaction, testDb, endpointHelper);
        endpointHelper.AddAllowedTable(transaction, DbSchema::kPeopleTable);

        crow::response resp = GetPersonPhoto(endpointHelper, privateId);
        EXPECT_EQ(resp.code, 200) << resp.body;
        EXPECT_EQ(resp.get_header_value("Cache-Control"), "private, no-cache");
        // The accepted row stays public for a signed-in caller too.
        EXPECT_EQ(GetPersonPhoto(endpointHelper, publicId).get_header_value("Cache-Control"),
                  "public, no-cache");
    });
    Auth::ServerConfig::Shutdown();
}

TEST(GetScaledPhotoTest, RowTheRuleRefusesIsRefusedToASignedInStranger) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RowTheRuleRefusesIsRefusedToASignedInStranger", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        int64_t publicId = AddPersonWithPhoto(transaction, testDb, "one@example.com");
        int64_t privateId = AddPersonWithPhoto(transaction, testDb, "two@example.com");
        ListPeople(endpointHelper, publicId);
        SignIn(transaction, testDb, endpointHelper);

        crow::response resp = GetPersonPhoto(endpointHelper, privateId);
        EXPECT_EQ(resp.code, 400);
        Json::Value body = Json::Value::FromText(resp.body);
        EXPECT_EQ(body["type"].Get<std::string>(), ErrorCodes::kValidationError);
    });
    Auth::ServerConfig::Shutdown();
}

// An unlisted table is refused before the transaction; its rows never reach the rule.
TEST(GetScaledPhotoTest, UnlistedTableNeverReachesTheRule) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("UnlistedTableNeverReachesTheRule", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        int calls = 0;
        PublicPhotoTables publicPhotoTables{ { "some_other_table" } };
        publicPhotoTables.isRowPublic = [&calls](const DatabaseHelper&, Transaction&,
                                                 std::string_view, int64_t) {
            ++calls;
            return true;
        };
        endpointHelper.GetWebApp().SetService<PublicPhotoTables>(
            std::make_shared<PublicPhotoTables>(std::move(publicPhotoTables)));

        EXPECT_EQ(GetPersonPhoto(endpointHelper, 1).code, 401);
        EXPECT_EQ(calls, 0);
    });
    Auth::ServerConfig::Shutdown();
}

// ---- the caller's own photo ----

int64_t PersonIdOf(Transaction& transaction, TestDatabaseUtil& testDb, const std::string& email) {
    return std::stoll(TableHelpers::People(testDb.GetDatabaseHelper())
        .LookupPersonByEmail(transaction, email).at(std::string(DbSchema::kPeopleId)));
}

void AddPhoto(Transaction& transaction, TestDatabaseUtil& testDb, int64_t personId) {
    TableHelpers::PhotoSupportTables photoSupportTables(testDb.GetDatabaseHelper());
    if (!photoSupportTables.IsPhotoSupportedForTable(transaction, DbSchema::kPeopleTable)) {
        photoSupportTables.AddPhotoSupportTable(transaction, std::string(DbSchema::kPeopleTable));
    }
    Images::ImageHelper(testDb.GetDatabaseHelper()).UploadAndAssociatePhoto(
        transaction, std::string(DbSchema::kPeopleTable), personId, MakeTestJpeg(64, 48), "jpeg");
}

TEST(GetScaledPhotoTest, ASignedInPersonReadsTheirOwnPhoto) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("OwnScaledPhoto", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        SignIn(transaction, testDb, endpointHelper);
        const int64_t ownId = PersonIdOf(transaction, testDb, "reader@example.com");

        // None yet: what an admin gets for a row with no photo.
        crow::response none = GetPersonPhoto(endpointHelper, ownId);
        EXPECT_EQ(none.code, 404);
        // Kept by a shared cache, it would tell the next person who asks.
        EXPECT_EQ(none.get_header_value("Cache-Control"), "private, no-cache");

        AddPhoto(transaction, testDb, ownId);
        crow::response resp = GetPersonPhoto(endpointHelper, ownId);
        EXPECT_EQ(resp.code, 200) << resp.body;
        EXPECT_EQ(resp.get_header_value("Content-Type"), "image/jpeg");
        EXPECT_FALSE(resp.body.empty());
        // Never for a shared cache to keep.
        EXPECT_EQ(resp.get_header_value("Cache-Control"), "private, no-cache");
    });
    Auth::ServerConfig::Shutdown();
}

TEST(GetScaledPhotoTest, SomeoneElsesPhotoIsRefusedTheSameWayWithAndWithoutOne) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("OthersScaledPhoto", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        SignIn(transaction, testDb, endpointHelper);
        const int64_t withPhoto = AddPersonWithPhoto(transaction, testDb, "one@example.com");
        const int64_t withoutPhoto = TableHelpers::People(testDb.GetDatabaseHelper())
            .AddPerson(transaction, "two@example.com", "No", "Photo", "hash");

        crow::response has = GetPersonPhoto(endpointHelper, withPhoto);
        crow::response hasNot = GetPersonPhoto(endpointHelper, withoutPhoto);
        crow::response nobody = GetPersonPhoto(endpointHelper, withoutPhoto + 1000);
        EXPECT_EQ(has.code, 400);
        EXPECT_EQ(Json::Value::FromText(has.body)["type"].Get<std::string>(),
                  ErrorCodes::kValidationError);
        EXPECT_EQ(hasNot.code, has.code);
        EXPECT_EQ(hasNot.body, has.body);
        EXPECT_EQ(nobody.code, has.code);
        EXPECT_EQ(nobody.body, has.body);
    });
    Auth::ServerConfig::Shutdown();
}

TEST(GetScaledPhotoTest, SignedOutStillNeedsALogin) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SignedOutScaledPhoto", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t personId = AddPersonWithPhoto(transaction, testDb, "one@example.com");
        EXPECT_EQ(GetPersonPhoto(endpointHelper, personId).code, 401);
        // A signed-out session's own person id.
        EXPECT_NE(GetPersonPhoto(endpointHelper, -1).code, 200);
    });
    Auth::ServerConfig::Shutdown();
}

TEST(GetScaledPhotoTest, AReaderOfTheTableStillReadsAnyonesPhoto) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AdminScaledPhoto", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        const int64_t personId = AddPersonWithPhoto(transaction, testDb, "one@example.com");
        SignIn(transaction, testDb, endpointHelper);
        TableHelpers::RoleAssignments(testDb.GetDatabaseHelper()).AddRoleAssignment(
            transaction, PersonIdOf(transaction, testDb, "reader@example.com"),
            TableHelpers::Roles(testDb.GetDatabaseHelper()).AddRole(
                transaction, std::string(DbSchema::kRoleNameAdmin), "Administrator"));
        endpointHelper.AddAdminTopLevelTable(transaction, DbSchema::kPeopleTable);

        crow::response resp = GetPersonPhoto(endpointHelper, personId);
        EXPECT_EQ(resp.code, 200) << resp.body;
        EXPECT_EQ(resp.get_header_value("Cache-Control"), "private, no-cache");
    });
    Auth::ServerConfig::Shutdown();
}

TEST(GetScaledPhotoTest, ARowIdThatIsNotAPersonsIsRefused) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("BadScaledPhotoId", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        SignIn(transaction, testDb, endpointHelper);
        for (const char* id : {"abc", "-1", "0", "9223372036854775807", "99999999999999999999",
                               "-99999999999999999999", "1;2", "1e3", "%00"}) {
            crow::request req;
            req.method = crow::HTTPMethod::Get;
            req.url = std::string("/api/get_scaled_photo/people/") + id + "/32/24";
            crow::response resp;
            EXPECT_NO_THROW(endpointHelper.GetWebApp().GetApp().handle_full(req, resp)) << id;
            // Refused by the rule, or no such address; never the 500 of an exception.
            EXPECT_TRUE(resp.code == 400 || resp.code == 404) << id << " " << resp.code;
        }
    });
    Auth::ServerConfig::Shutdown();
}

TEST(GetScaledPhotoTest, IsRowPublicNeedsTheTableListed) {
    PublicPhotoTables publicPhotoTables{ { "listed" } };
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("IsRowPublicNeedsTheTableListed", [&](Transaction& transaction) {
        DatabaseHelper databaseHelper = testDb.GetDatabaseHelper();
        EXPECT_TRUE(publicPhotoTables.IsRowPublic(databaseHelper, transaction, "listed", 1));
        EXPECT_FALSE(publicPhotoTables.IsRowPublic(databaseHelper, transaction, "unlisted", 1));
        publicPhotoTables.isRowPublic = [](const DatabaseHelper&, Transaction&,
                                           std::string_view, int64_t id) { return id == 2; };
        EXPECT_FALSE(publicPhotoTables.IsRowPublic(databaseHelper, transaction, "listed", 1));
        EXPECT_TRUE(publicPhotoTables.IsRowPublic(databaseHelper, transaction, "listed", 2));
        EXPECT_FALSE(publicPhotoTables.IsRowPublic(databaseHelper, transaction, "unlisted", 2));
    });
}

}  // namespace
}  // namespace Endpoints
