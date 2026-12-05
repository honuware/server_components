#include "public_photo.h"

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
#include "business_logic/auth/server_config.h"
#include "business_logic/images/image_helper.h"
#include "db_schema/people.h"
#include "sql_util/table_helpers/people.h"
#include "sql_util/table_helpers/photo_support_tables.h"
#include "test/src/util/database_test_helper.h"

// Beta feedback 9.8 — the public photo route. `people` stands in for an app's
// public table, as in get_scaled_photo_test: listed, it is public; unlisted, it
// is private, and the route must refuse it.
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
    boost::gil::write_view(stream, boost::gil::const_view(img), boost::gil::jpeg_tag());
    stream.flush();
    return result;
}

void SupportPhotosOnPeople(Transaction& transaction, TestDatabaseUtil& testDb) {
    TableHelpers::PhotoSupportTables photoSupportTables(testDb.GetDatabaseHelper());
    if (!photoSupportTables.IsPhotoSupportedForTable(transaction, DbSchema::kPeopleTable)) {
        photoSupportTables.AddPhotoSupportTable(transaction, std::string(DbSchema::kPeopleTable));
    }
}

void UploadPhoto(Transaction& transaction, TestDatabaseUtil& testDb, int64_t personId,
                 int width, int height) {
    SupportPhotosOnPeople(transaction, testDb);
    Images::UploadResult uploaded = Images::ImageHelper(testDb.GetDatabaseHelper())
        .UploadAndAssociatePhoto(transaction, std::string(DbSchema::kPeopleTable), personId,
                                 MakeTestJpeg(width, height), "jpeg");
    ASSERT_TRUE(uploaded.success) << uploaded.errorMessage;
}

int64_t AddPersonWithPhoto(Transaction& transaction, TestDatabaseUtil& testDb,
                           const std::string& email) {
    TableHelpers::People people(testDb.GetDatabaseHelper());
    int64_t personId = people.AddPerson(transaction, email, "Test", "Person", "hash");
    UploadPhoto(transaction, testDb, personId, 64, 48);
    return personId;
}

// The photo's current stamp, read the way the route reads it.
int64_t StampOf(Transaction& transaction, TestDatabaseUtil& testDb, int64_t personId) {
    std::optional<Images::SourcePhotoInfo> source =
        Images::ImageHelper(testDb.GetDatabaseHelper())
            .GetSourcePhotoForItem(transaction, DbSchema::kPeopleTable, personId);
    return source.has_value() ? source->lastUpdatedAtUs : 0;
}

void ListPeople(EndpointTestHelper& endpointHelper, std::optional<int64_t> onlyRow = std::nullopt) {
    PublicPhotoTables publicPhotoTables{ { std::string(DbSchema::kPeopleTable) } };
    if (onlyRow) {
        publicPhotoTables.isRowPublic = [onlyRow](const DatabaseHelper&, Transaction&,
                                                  std::string_view, int64_t id) {
            return id == *onlyRow;
        };
    }
    endpointHelper.GetWebApp().SetService<PublicPhotoTables>(
        std::make_shared<PublicPhotoTables>(std::move(publicPhotoTables)));
}

crow::response GetPublic(EndpointTestHelper& endpointHelper, std::string_view table,
                         int64_t id, std::optional<std::string> stamp) {
    crow::request req;
    req.method = crow::HTTPMethod::Get;
    req.url = "/api/public_photo/" + std::string(table) + "/" + std::to_string(id) + "/32/24";
    if (stamp) {
        req.url_params = crow::query_string("?v=" + *stamp);
    }
    crow::response resp;
    endpointHelper.GetWebApp().GetApp().handle_full(req, resp);
    return resp;
}

TEST(PublicPhotoTest, BuildsTheAddressWithItsStamp) {
    EXPECT_EQ(PublicPhotoPath("classes", 7, 300, 200, 1234),
              "/api/public_photo/classes/7/300/200?v=1234");
}

TEST(PublicPhotoTest, TheCurrentStampServesTheBytesForAYear) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TheCurrentStampServesTheBytesForAYear", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        int64_t personId = AddPersonWithPhoto(transaction, testDb, "one@example.com");
        ListPeople(endpointHelper);
        const std::string stamp = std::to_string(StampOf(transaction, testDb, personId));

        crow::response resp = GetPublic(endpointHelper, DbSchema::kPeopleTable, personId, stamp);
        EXPECT_EQ(resp.code, 200) << resp.body;
        EXPECT_EQ(resp.get_header_value("Content-Type"), "image/jpeg");
        EXPECT_EQ(resp.get_header_value("Cache-Control"), "public, max-age=31536000, immutable");
        EXPECT_EQ(resp.get_header_value("X-Content-Type-Options"), "nosniff");
        EXPECT_EQ(resp.get_header_value("ETag"), "\"" + stamp + "\"");
        EXPECT_FALSE(resp.body.empty());
        // Kept by a shared cache, so it must never set a cookie.
        EXPECT_EQ(resp.get_header_value("Set-Cookie"), "");
    });
    Auth::ServerConfig::Shutdown();
}

TEST(PublicPhotoTest, NoStampRedirectsToTheCurrentOneForAMinute) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("NoStampRedirectsToTheCurrentOneForAMinute", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        int64_t personId = AddPersonWithPhoto(transaction, testDb, "one@example.com");
        ListPeople(endpointHelper);

        crow::response resp = GetPublic(endpointHelper, DbSchema::kPeopleTable, personId, std::nullopt);
        EXPECT_EQ(resp.code, 302);
        EXPECT_EQ(resp.get_header_value("Location"),
                  PublicPhotoPath(DbSchema::kPeopleTable, personId, 32, 24,
                                  StampOf(transaction, testDb, personId)));
        EXPECT_EQ(resp.get_header_value("Cache-Control"), "public, max-age=60");
        EXPECT_TRUE(resp.body.empty());
    });
    Auth::ServerConfig::Shutdown();
}

TEST(PublicPhotoTest, AStaleStampIsRedirectedAndAReplacedPhotoHasANewAddress) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AStaleStampIsRedirected", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        int64_t personId = AddPersonWithPhoto(transaction, testDb, "one@example.com");
        ListPeople(endpointHelper);
        const int64_t oldStamp = StampOf(transaction, testDb, personId);

        UploadPhoto(transaction, testDb, personId, 80, 60);
        const int64_t newStamp = StampOf(transaction, testDb, personId);
        ASSERT_NE(newStamp, oldStamp);

        crow::response stale = GetPublic(endpointHelper, DbSchema::kPeopleTable, personId,
                                         std::to_string(oldStamp));
        EXPECT_EQ(stale.code, 302);
        EXPECT_EQ(stale.get_header_value("Location"),
                  PublicPhotoPath(DbSchema::kPeopleTable, personId, 32, 24, newStamp));

        EXPECT_EQ(GetPublic(endpointHelper, DbSchema::kPeopleTable, personId,
                            std::to_string(newStamp)).code, 200);
    });
    Auth::ServerConfig::Shutdown();
}

// People's own photos stay on get_scaled_photo: an unlisted table is not found
// here, whoever asks.
TEST(PublicPhotoTest, AnUnlistedTableIsNotFound) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AnUnlistedTableIsNotFound", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        int64_t personId = AddPersonWithPhoto(transaction, testDb, "one@example.com");
        const std::string stamp = std::to_string(StampOf(transaction, testDb, personId));
        endpointHelper.GetWebApp().SetService<PublicPhotoTables>(
            std::make_shared<PublicPhotoTables>(PublicPhotoTables{ { "some_other_table" } }));

        EXPECT_EQ(GetPublic(endpointHelper, DbSchema::kPeopleTable, personId, stamp).code, 404);
        EXPECT_EQ(GetPublic(endpointHelper, DbSchema::kPeopleTable, personId, std::nullopt).code, 404);
    });
    Auth::ServerConfig::Shutdown();
}

TEST(PublicPhotoTest, NothingIsPublicWithoutTheAppsList) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("NothingIsPublicWithoutTheAppsList", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        int64_t personId = AddPersonWithPhoto(transaction, testDb, "one@example.com");
        EXPECT_EQ(GetPublic(endpointHelper, DbSchema::kPeopleTable, personId, std::nullopt).code, 404);
    });
    Auth::ServerConfig::Shutdown();
}

// A listed table can keep a row private (H15); here that row is not found.
TEST(PublicPhotoTest, ARowTheRuleRefusesIsNotFound) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ARowTheRuleRefusesIsNotFound", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        int64_t publicId = AddPersonWithPhoto(transaction, testDb, "one@example.com");
        int64_t privateId = AddPersonWithPhoto(transaction, testDb, "two@example.com");
        ListPeople(endpointHelper, publicId);

        EXPECT_EQ(GetPublic(endpointHelper, DbSchema::kPeopleTable, privateId,
                            std::to_string(StampOf(transaction, testDb, privateId))).code, 404);
        EXPECT_EQ(GetPublic(endpointHelper, DbSchema::kPeopleTable, publicId, std::nullopt).code, 302);
    });
    Auth::ServerConfig::Shutdown();
}

TEST(PublicPhotoTest, ARowWithoutAPhotoIsNotFound) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ARowWithoutAPhotoIsNotFound", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        SupportPhotosOnPeople(transaction, testDb);
        TableHelpers::People people(testDb.GetDatabaseHelper());
        int64_t personId = people.AddPerson(transaction, "bare@example.com", "No", "Photo", "hash");
        ListPeople(endpointHelper);
        EXPECT_EQ(GetPublic(endpointHelper, DbSchema::kPeopleTable, personId, std::nullopt).code, 404);
    });
    Auth::ServerConfig::Shutdown();
}

}  // namespace
}  // namespace Endpoints
