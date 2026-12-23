#include "confirm_email_change.h"

#include <regex>

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include "business_logic/auth/email_change_helper.h"
#include "business_logic/auth/person.h"
#include "db_schema/auth_events.h"
#include "endpoints/endpoint_test_helper.h"
#include "endpoints/web_app.h"
#include "sql_util/table_helpers/people.h"
#include "util/json_value.h"
#include "util/mail/mail_helper_test_util.h"
#include "util/secrets/secrets_helper_test_util.h"
#include "util/thread_pool.h"

// Security finding S3. The link comes from a real EmailChangeHelper request,
// read out of the mail it sends; no session cookie is set, as the link may be
// opened in a browser that never signed in. The ThreadPool is flushed after
// every request (the notice to the old address is queued on it).

namespace Endpoints {
namespace {

using ::testing::HasSubstr;

constexpr std::string_view kGenericFailure = "email change link is invalid or expired";
constexpr std::string_view kOldEmail = "alice@example.com";
constexpr std::string_view kNewEmail = "alice.new@example.org";

crow::response PostConfirm(
    EndpointTestHelper& endpointHelper, std::string_view email,
    std::string_view newEmail, std::string_view secret) {
    Json::JsonObject body;
    if (!email.empty()) body["email"] = std::string(email);
    if (!newEmail.empty()) body["new_email"] = std::string(newEmail);
    if (!secret.empty()) body["secret"] = std::string(secret);
    crow::request req;
    req.method = crow::HTTPMethod::Post;
    req.url = "/api/confirm_email_change";
    req.body = Json::Value(std::move(body)).ToString();
    req.add_header("User-Agent", "UnitTestUA/S3");
    crow::response resp;
    endpointHelper.GetWebApp().GetApp().handle_full(req, resp);
    ThreadPool::GetInstance().Shutdown();
    return resp;
}

std::string Detail(const crow::response& resp) {
    return Json::Value::FromText(resp.body)["detail"].Get<std::string>();
}

// Signs Alice up, asks for the change, and returns the secret from the link
// in the mail it sent.
std::string AliceAsksToMove(
    Transaction& transaction, TestDatabaseUtil& testDb,
    EndpointTestHelper& endpointHelper, int64_t& outPersonId) {
    Auth::PersonHelper personHelper(testDb.GetDatabaseHelper());
    personHelper.CreateFullyValidatedUser(
        transaction, Auth::PersonInfo{ std::string(kOldEmail), "Alice", "Smith" }, "pw");
    TableHelpers::People people(testDb.GetDatabaseHelper());
    outPersonId = std::stoll(people.LookupPersonByEmail(transaction, kOldEmail).at("id"));
    auto mail = ::Mail::Test::MakeTestMailHelper();
    Auth::EmailChangeHelper helper(testDb.GetDatabaseHelper());
    EXPECT_EQ(helper.RequestChange(transaction, endpointHelper.GetSecretsHelper(), mail,
                                   outPersonId, "pw", kNewEmail),
              Auth::EmailChangeRequestOutcome::Mailed);
    ThreadPool::GetInstance().Shutdown();
    EXPECT_EQ(mail->GetMessages().size(), 1u);
    if (mail->GetMessages().empty()) {
        return {};
    }
    const std::string body = mail->GetMessages()[0].GetBodyHtml();
    std::smatch match;
    EXPECT_TRUE(std::regex_search(body, match, std::regex("secret=([A-Za-z0-9_-]+)")));
    return match.size() > 1 ? match[1].str() : std::string();
}

std::string EmailOf(Transaction& transaction, TestDatabaseUtil& testDb, int64_t personId) {
    TableHelpers::People people(testDb.GetDatabaseHelper());
    return people.GetPersonById(transaction, personId).at("email");
}

TEST(ConfirmEmailChangeTest, TheLinkChangesTheEmailAndTellsTheOldAddress) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ConfirmEmailChangeChanges", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        int64_t personId = 0;
        const std::string secret = AliceAsksToMove(transaction, testDb, endpointHelper, personId);

        crow::response resp = PostConfirm(endpointHelper, kOldEmail, kNewEmail, secret);

        EXPECT_EQ(resp.code, 200);
        EXPECT_EQ(Json::Value::FromText(resp.body)["email"].Get<std::string>(),
                  std::string(kNewEmail));
        EXPECT_EQ(EmailOf(transaction, testDb, personId), std::string(kNewEmail));
        Auth::PersonHelper personHelper(testDb.GetDatabaseHelper());
        EXPECT_TRUE(personHelper.IsPerson(transaction, kNewEmail)) << "verified at the new address";

        const auto& messages = endpointHelper.GetMailHelper()->GetMessages();
        ASSERT_EQ(messages.size(), 1u);
        EXPECT_EQ(messages[0].GetTo()[0].address, std::string(kOldEmail));
        EXPECT_THAT(messages[0].GetBodyHtml(), HasSubstr(std::string(kNewEmail)));

        KeyValueTableArray rows = transaction.RunSqlStatementReturningKeyValueTableArray(
            "SELECT person_id, user_agent, detail_json FROM auth_events WHERE kind = $1",
            std::string(DbSchema::kAuthEventsKindEmailChanged));
        ASSERT_EQ(rows.size(), 1u);
        EXPECT_EQ(rows[0].at("person_id"), std::to_string(personId));
        EXPECT_EQ(rows[0].at("user_agent"), "UnitTestUA/S3");
        EXPECT_THAT(rows[0].at("detail_json"), HasSubstr(std::string(kOldEmail)));

        // Once only.
        crow::response again = PostConfirm(endpointHelper, kNewEmail, kNewEmail, secret);
        EXPECT_EQ(again.code, 400);
        EXPECT_EQ(Detail(again), kGenericFailure);
    });
}

TEST(ConfirmEmailChangeTest, ABadLinkGetsOneGenericAnswerAndChangesNothing) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ConfirmEmailChangeBadLink", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        int64_t personId = 0;
        const std::string secret = AliceAsksToMove(transaction, testDb, endpointHelper, personId);

        crow::response wrongSecret = PostConfirm(endpointHelper, kOldEmail, kNewEmail, "wrong");
        crow::response otherAddress =
            PostConfirm(endpointHelper, kOldEmail, "mallory@example.net", secret);
        crow::response noSuchAccount =
            PostConfirm(endpointHelper, "nobody@example.com", kNewEmail, secret);

        for (const crow::response* resp : { &wrongSecret, &otherAddress, &noSuchAccount }) {
            EXPECT_EQ(resp->code, 400);
            EXPECT_EQ(Detail(*resp), kGenericFailure);
        }
        EXPECT_EQ(EmailOf(transaction, testDb, personId), std::string(kOldEmail));
        EXPECT_TRUE(endpointHelper.GetMailHelper()->GetMessages().empty());
    });
}

TEST(ConfirmEmailChangeTest, AnAddressTakenMeanwhileIsRefused) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ConfirmEmailChangeTaken", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        int64_t personId = 0;
        const std::string secret = AliceAsksToMove(transaction, testDb, endpointHelper, personId);
        Auth::PersonHelper personHelper(testDb.GetDatabaseHelper());
        personHelper.CreateFullyValidatedUser(
            transaction, Auth::PersonInfo{ std::string(kNewEmail), "Owner", "Real" }, "pw2");

        crow::response resp = PostConfirm(endpointHelper, kOldEmail, kNewEmail, secret);

        EXPECT_EQ(resp.code, 400);
        EXPECT_EQ(Detail(resp), "Another account already uses that email address.");
        EXPECT_EQ(EmailOf(transaction, testDb, personId), std::string(kOldEmail));
    });
}

TEST(ConfirmEmailChangeTest, EachFieldIsRequired) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ConfirmEmailChangeFields", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);

        EXPECT_EQ(Detail(PostConfirm(endpointHelper, "", kNewEmail, "s")), "email is required");
        EXPECT_EQ(Detail(PostConfirm(endpointHelper, kOldEmail, "", "s")), "new_email is required");
        EXPECT_EQ(Detail(PostConfirm(endpointHelper, kOldEmail, kNewEmail, "")), "secret is required");
    });
}

}  // namespace
}  // namespace Endpoints
