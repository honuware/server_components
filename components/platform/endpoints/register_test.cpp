#include "register.h"

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include "business_logic/tenancy/tenant_resolver.h"
#include "business_logic/tenancy/tenant_resources.h"
#include "db_schema/login_attempts.h"
#include "endpoints/endpoint_test_helper.h"
#include "endpoints/web_app.h"
#include "sql_util/table_helpers/login_attempts.h"
#include "sql_util/table_helpers/people.h"
#include "util/error_codes.h"
#include "util/json_value.h"
#include "util/mail/mail_helper_test_util.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"

namespace Endpoints {
namespace {

using ::testing::HasSubstr;
using ::testing::Not;

constexpr int64_t kHourUs = 3600LL * 1000000LL;

crow::response PostRegister(
    EndpointTestHelper& endpointHelper, std::string_view email,
    const std::string& ip = "", std::string_view firstName = "Alice") {
    crow::request req;
    req.method = crow::HTTPMethod::Post;
    req.url = "/api/register";
    req.body = Json::Value(Json::JsonObject{
        {"first_name", std::string(firstName)},
        {"last_name", "Smith"},
        {"email", std::string(email)},
        {"password", "Password123!"} }).ToString();
    req.remote_ip_address = ip;
    crow::response resp;
    endpointHelper.GetWebApp().GetApp().handle_full(req, resp);
    return resp;
}

// Runs each of the endpoint's transactions in a savepoint of the test's own, so
// one that fails is undone by itself and the ones before it are kept, as they
// are when each really is a transaction.
class SavepointTransactionProvider : public TransactionProvider {
public:
    explicit SavepointTransactionProvider(TransactionProviderPtr inner)
        : inner_(std::move(inner)) {}

    void RunInTransaction(DatabaseFunc databaseFunc) override {
        inner_->RunInTransaction([&](Transaction& transaction) {
            transaction.RunSqlStatement("SAVEPOINT endpoint_transaction");
            try {
                databaseFunc(transaction);
            } catch (...) {
                transaction.RunSqlStatement("ROLLBACK TO SAVEPOINT endpoint_transaction");
                throw;
            }
            transaction.RunSqlStatement("RELEASE SAVEPOINT endpoint_transaction");
        });
    }

private:
    TransactionProviderPtr inner_;
};

void KeepEachTransactionApart(EndpointTestHelper& endpointHelper) {
    WebApp& webApp = endpointHelper.GetWebApp();
    Tenancy::TenantResourcesPtr resources =
        webApp.GetTenantResourceRegistry()->GetOrCreate(
            webApp.GetTenantResolver()->Resolve(
                EndpointTestHelper::kDefaultTestSiteKey).value());
    resources->transactionProvider =
        std::make_shared<SavepointTransactionProvider>(resources->transactionProvider);
}

bool HasAccount(Transaction& transaction, TestDatabaseUtil& testDb, std::string_view email) {
    TableHelpers::People people(testDb.GetDatabaseHelper());
    return !people.LookupPersonByEmail(transaction, email).empty();
}

TEST(RegisterTest, CreatesTheAccountAndSendsOneActivationMail) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RegisterOnce", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);

        EXPECT_EQ(PostRegister(endpointHelper, "alice@example.com", "10.0.0.1").code, 200);

        EXPECT_TRUE(HasAccount(transaction, testDb, "alice@example.com"));
        ASSERT_EQ(endpointHelper.GetMailHelper()->GetMessages().size(), 1u);
        EXPECT_EQ(endpointHelper.GetMailHelper()->GetMessages()[0].GetTo()[0].address,
                  "alice@example.com");
    });
}

TEST(RegisterTest, MarkupTypedAsANameReachesTheMailAsText) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RegisterMarkup", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);

        PostRegister(endpointHelper, "target@example.com", "10.0.0.1",
                     "<h1>Your payment failed</h1><a href=\"https://evil.example\">Pay</a>");

        ASSERT_EQ(endpointHelper.GetMailHelper()->GetMessages().size(), 1u);
        const std::string body =
            endpointHelper.GetMailHelper()->GetMessages()[0].GetBodyHtml();
        EXPECT_THAT(body, Not(HasSubstr("<h1>Your payment failed")));
        EXPECT_THAT(body, Not(HasSubstr("<a href=\"https://evil.example\">")));
        EXPECT_THAT(body, HasSubstr("&lt;h1&gt;Your payment failed&lt;/h1&gt;"));
    });
}

TEST(RegisterTest, TheRequestAfterTheIpCapGets429AndSendsNoMail) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RegisterIpCap", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.GetSecretsHelper()->AddSecret(
            transaction, Secrets::kAuthRegisterMaxRequestsPerIpPerWindow, "2");

        EXPECT_EQ(PostRegister(endpointHelper, "one@example.com", "10.0.0.1").code, 200);
        EXPECT_EQ(PostRegister(endpointHelper, "two@example.com", "10.0.0.1").code, 200);
        crow::response refused = PostRegister(endpointHelper, "three@example.com", "10.0.0.1");

        EXPECT_EQ(refused.code, 429);
        EXPECT_EQ(Json::Value::FromText(refused.body)["type"].Get<std::string>(),
                  ErrorCodes::kTooManyAttempts);
        EXPECT_EQ(endpointHelper.GetMailHelper()->GetMessages().size(), 2u);
        EXPECT_FALSE(HasAccount(transaction, testDb, "three@example.com"));

        // Someone else, somewhere else, can still register.
        EXPECT_EQ(PostRegister(endpointHelper, "four@example.com", "10.0.0.2").code, 200);
    });
}

TEST(RegisterTest, TooManyRequestsForOneAddressGet429AndSendNoMail) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RegisterEmailCap", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        TableHelpers::LoginAttempts attempts(testDb.GetDatabaseHelper());
        for (int i = 0; i < 5; ++i) {
            attempts.RecordAttempt(transaction, "target@example.com",
                "10.0.0." + std::to_string(i),
                DbSchema::kLoginAttemptsKindRegister, /*success=*/true);
        }

        // Spaces and capitals are the same address, as they are for the account.
        EXPECT_EQ(PostRegister(endpointHelper, " Target@Example.com", "203.0.113.9").code, 429);
        EXPECT_TRUE(endpointHelper.GetMailHelper()->GetMessages().empty());
        EXPECT_FALSE(HasAccount(transaction, testDb, "target@example.com"));
    });
}

TEST(RegisterTest, ARegistrationThatFailsStillCountsTowardsTheAddressCap) {
    // An address has one account, so asking again for the same one fails. Those
    // failures have to count, or the address would never reach its cap.
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RegisterFailureCounts", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        KeepEachTransactionApart(endpointHelper);
        endpointHelper.GetSecretsHelper()->AddSecret(
            transaction, Secrets::kAuthRegisterMaxRequestsPerEmailPerWindow, "2");

        EXPECT_EQ(PostRegister(endpointHelper, "alice@example.com", "10.0.0.1").code, 200);
        EXPECT_EQ(PostRegister(endpointHelper, "alice@example.com", "10.0.0.2").code, 400);

        TableHelpers::LoginAttempts attempts(testDb.GetDatabaseHelper());
        EXPECT_EQ(attempts.RecentAttemptCountForEmail(transaction, "alice@example.com",
                      DbSchema::kLoginAttemptsKindRegister, kHourUs), 2);
        EXPECT_EQ(PostRegister(endpointHelper, "alice@example.com", "10.0.0.3").code, 429);
        EXPECT_EQ(endpointHelper.GetMailHelper()->GetMessages().size(), 1u);
    });
}

TEST(RegisterTest, OnlyRequestsThatWereLetThroughCount) {
    // A refused request isn't counted, so waiting out the window is enough;
    // one with a field missing never reaches the gate.
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RegisterCounts", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.GetSecretsHelper()->AddSecret(
            transaction, Secrets::kAuthRegisterMaxRequestsPerIpPerWindow, "1");

        EXPECT_EQ(PostRegister(endpointHelper, "", "10.0.0.1").code, 400);
        EXPECT_EQ(PostRegister(endpointHelper, "one@example.com", "10.0.0.1").code, 200);
        EXPECT_EQ(PostRegister(endpointHelper, "two@example.com", "10.0.0.1").code, 429);

        TableHelpers::LoginAttempts attempts(testDb.GetDatabaseHelper());
        EXPECT_EQ(attempts.RecentAttemptCountForIp(transaction, "10.0.0.1",
                      DbSchema::kLoginAttemptsKindRegister, kHourUs), 1);
        EXPECT_EQ(attempts.RecentAttemptCountForEmail(transaction, "one@example.com",
                      DbSchema::kLoginAttemptsKindRegister, kHourUs), 1);
    });
}

}  // namespace
}  // namespace Endpoints
