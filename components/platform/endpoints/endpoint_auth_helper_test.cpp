#include <gtest/gtest.h>
#include "endpoint_auth_helper.h"

#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <streambuf>
#include <string>

#include "endpoints/endpoint_test_helper.h"
#include "business_logic/auth/server_config.h"
#include "business_logic/tenancy/tenant_resources.h"
#include "db_schema/permissions.h"
#include "sql_util/table_helpers/permissions.h"
#include "sql_util/database_access/transaction_provider.h"
#include "test/src/util/database_test_helper.h"
#include "endpoints/console_test_helper.h"
#include "business_logic/console/support_rules.h"
#include "sql_util/table_helpers/people.h"

namespace {

TEST(EndpointAuthHelperTest, InitializeBasic) {
    // Placeholder test - intentionally empty for now.
}

// RAII stdout capture: LogError() writes to std::cout.
class CoutCapture {
public:
    CoutCapture() : original_(std::cout.rdbuf(buffer_.rdbuf())) {}
    ~CoutCapture() { std::cout.rdbuf(original_); }
    CoutCapture(const CoutCapture&) = delete;
    CoutCapture& operator=(const CoutCapture&) = delete;
    std::string str() const { return buffer_.str(); }
private:
    std::stringstream buffer_;
    std::streambuf* original_;
};

class DeadTransactionProvider : public TransactionProvider {
public:
    void RunInTransaction(DatabaseFunc) override {
        throw std::runtime_error("Lost connection to the database server");
    }
};

size_t CountOccurrences(const std::string& text, const std::string& needle) {
    size_t count = 0;
    for (size_t pos = text.find(needle); pos != std::string::npos;
         pos = text.find(needle, pos + needle.size())) {
        ++count;
    }
    return count;
}

// Finishing website Phase 4.3. Initialize() swallows a failure while restoring
// the session, so the request carries on signed-out. On 10/15/2026 a dead
// database connection failed EVERY request there and nothing reached the log.
// Now it is logged -- once a minute, not once per request.
TEST(EndpointAuthHelperTest, SwallowedSetupFailureIsLoggedOnceAMinute) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SetupFailureLogged", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        WebApp& app = endpointHelper.GetWebApp();
        // The site's pool is dead, as on 10/15.
        app.SetTenantResourceRegistry(std::make_shared<Tenancy::TenantResourceRegistry>(
            [](const Tenancy::TenantContext& context) {
                auto resources = std::make_shared<Tenancy::TenantResources>();
                resources->context = context;
                resources->transactionProvider =
                    std::make_shared<DeadTransactionProvider>();
                return resources;
            }));

        crow::request req;
        req.url = "/api/classes";
        std::string captured;
        {
            CoutCapture capture;
            for (int request = 0; request < 3; ++request) {
                crow::response resp;
                EndpointAuthHelper helper(app, req, resp);
                EXPECT_NO_THROW(helper.Initialize());
                // The request still carries on, signed out.
                EXPECT_FALSE(helper.GetSession().IsLoggedIn());
            }
            captured = capture.str();
        }

        EXPECT_EQ(CountOccurrences(captured, "[endpoint_auth] event=request_setup_failed"), 1u)
            << "captured: " << captured;
        EXPECT_NE(captured.find("Lost connection to the database server"), std::string::npos);
        EXPECT_NE(captured.find("path=/api/classes"), std::string::npos);
    });

    Auth::ServerConfig::Shutdown();
}

// A healthy request writes nothing.
TEST(EndpointAuthHelperTest, ASuccessfulSetupLogsNothing) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SetupSucceedsQuietly", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        crow::request req;
        crow::response resp;
        std::string captured;
        {
            CoutCapture capture;
            EndpointAuthHelper helper(endpointHelper.GetWebApp(), req, resp);
            helper.Initialize();
            captured = capture.str();
        }
        EXPECT_EQ(captured.find("request_setup_failed"), std::string::npos)
            << "captured: " << captured;
    });

    Auth::ServerConfig::Shutdown();
}

// Beta feedback 9.4 — the page route's setup reads no session: it opens no
// transaction (the dead pool below would be logged if it did) and sends no
// cookie back, even for a request carrying a session cookie that doesn't exist.
TEST(EndpointAuthHelperTest, TenantOnlySetupLeavesTheSessionAlone) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TenantOnlySetup", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        WebApp& app = endpointHelper.GetWebApp();
        app.SetTenantResourceRegistry(std::make_shared<Tenancy::TenantResourceRegistry>(
            [](const Tenancy::TenantContext& context) {
                auto resources = std::make_shared<Tenancy::TenantResources>();
                resources->context = context;
                resources->transactionProvider =
                    std::make_shared<DeadTransactionProvider>();
                return resources;
            }));

        crow::request req;
        req.url = "/classes/1";
        req.add_header("Cookie", "session_token=not-a-real-session");
        crow::response resp;
        std::string captured;
        {
            CoutCapture capture;
            EndpointAuthHelper helper(app, req, resp);
            EXPECT_NO_THROW(helper.InitializeTenantOnly());
            EXPECT_FALSE(helper.GetSession().IsLoggedIn());
            captured = capture.str();
        }
        EXPECT_EQ(captured.find("request_setup_failed"), std::string::npos)
            << "captured: " << captured;
        EXPECT_EQ(resp.get_header_value("Set-Cookie"), "");
    });

    Auth::ServerConfig::Shutdown();
}

// Beta feedback 11.11: a table the caller can't read is a sign-in problem when
// nobody is signed in (LoginRequiredError, answered 401, so the SPA restores a
// session that ran out), and a bad request when someone is (400, as before).
TEST(EndpointAuthHelperTest, RequireTableAllowedSignedOut) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RequireTableAllowedSignedOut", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.AddAllowedTable(transaction, "roles");

        crow::request req;
        crow::response resp;
        EndpointAuthHelper helper(endpointHelper.GetWebApp(), req, resp);
        helper.Initialize();
        ASSERT_FALSE(helper.GetSession().IsLoggedIn());

        // A public table is still readable signed out.
        EXPECT_NO_THROW(helper.RequireTableAllowed(transaction, "roles"));
        EXPECT_THROW(helper.RequireTableAllowed(transaction, "people"), LoginRequiredError);
        try {
            helper.RequireTableAllowed(transaction, "people");
        } catch (const LoginRequiredError& e) {
            EXPECT_STREQ(e.what(), "Login required");
        }
    });

    Auth::ServerConfig::Shutdown();
}

TEST(EndpointAuthHelperTest, RequireTableAllowedSignedInWithoutAccess) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RequireTableAllowedSignedIn", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        endpointHelper.AddAllowedTable(transaction, "roles");
        endpointHelper.SignInAsNewPerson(transaction, "no.access@example.com");

        crow::request req;
        crow::response resp;
        EndpointAuthHelper helper(endpointHelper.GetWebApp(), req, resp);
        helper.Initialize();
        ASSERT_TRUE(helper.GetSession().IsLoggedIn());

        EXPECT_NO_THROW(helper.RequireTableAllowed(transaction, "roles"));
        try {
            helper.RequireTableAllowed(transaction, "people");
            ADD_FAILURE() << "expected std::invalid_argument";
        } catch (const LoginRequiredError&) {
            ADD_FAILURE() << "a signed-in caller must not be asked to sign in";
        } catch (const std::invalid_argument& e) {
            EXPECT_STREQ(e.what(), "Table(people) is not an allowed table.");
        }
    });

    Auth::ServerConfig::Shutdown();
}

TEST(EndpointAuthHelperTest, RequireTableAllowedThroughAGrant) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RequireTableAllowedGrant", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        int64_t personId =
            endpointHelper.SignInAsNewPerson(transaction, "granted@example.com");
        endpointHelper.GrantPermissionToPerson(transaction, personId, "see_people");
        TableHelpers::Permissions permissions(testDb.GetDatabaseHelper());
        endpointHelper.AddAdminTablePermission(
            transaction, "people",
            std::stoll(permissions.GetPermission(transaction, "see_people")
                           .at(std::string(DbSchema::kPermissionsId))));

        crow::request req;
        crow::response resp;
        EndpointAuthHelper helper(endpointHelper.GetWebApp(), req, resp);
        helper.Initialize();
        EXPECT_NO_THROW(helper.RequireTableAllowed(transaction, "people"));
    });

    Auth::ServerConfig::Shutdown();
}

// A choice rule opens a table to a form's picker and to nothing else.
TEST(EndpointAuthHelperTest, RequireChoicesAllowedAsksEachRuleForThatTable) {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();

    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RequireChoicesAllowed", [&](Transaction& transaction) {
        EndpointTestHelper endpointHelper(transaction, testDb);
        WebApp& webApp = endpointHelper.GetWebApp();
        endpointHelper.AddAllowedTable(transaction, "roles");
        {
            crow::request req;
            crow::response resp;
            EndpointAuthHelper signedOut(webApp, req, resp);
            signedOut.Initialize();
            EXPECT_NO_THROW(signedOut.RequireChoicesAllowed(transaction, "roles"));
            EXPECT_THROW(signedOut.RequireChoicesAllowed(transaction, "people"), LoginRequiredError);
        }

        endpointHelper.SignInAsNewPerson(transaction, "chooser@example.com");
        crow::request req;
        crow::response resp;
        EndpointAuthHelper helper(webApp, req, resp);
        helper.Initialize();
        EXPECT_THROW(helper.RequireChoicesAllowed(transaction, "people"), std::invalid_argument);

        webApp.AddChoiceRule("people", [](EndpointAuthHelper&, Transaction&) { return false; });
        EXPECT_THROW(helper.RequireChoicesAllowed(transaction, "people"), std::invalid_argument);

        webApp.AddChoiceRule("people", [](EndpointAuthHelper& asked, Transaction&) {
            return asked.GetSession().IsLoggedIn();
        });
        EXPECT_EQ(webApp.GetChoiceRules("people").size(), 2u);
        EXPECT_TRUE(webApp.GetChoiceRules("login_attempts").empty());
        EXPECT_NO_THROW(helper.RequireChoicesAllowed(transaction, "people"));
        EXPECT_THROW(helper.RequireChoicesAllowed(transaction, "login_attempts"), std::invalid_argument);
        EXPECT_THROW(helper.RequireTableAllowed(transaction, "people"), std::invalid_argument);
    });

    Auth::ServerConfig::Shutdown();
}

// Multi-tenant Phase 12: the two checks a route of an app's own calls, and the
// settings that refuse a payment key whichever route saves it.
TEST(EndpointAuthHelperTest, ASupportSessionIsKnownAndSavesNoPaymentKey) {
    WithConsole("SupportAuthHelper", [](ConsoleDeployment& server) {
        const auto check = [&](bool isSupport) {
            crow::request request;
            request.add_header(std::string(Tenancy::kSiteHeaderName), "one");
            crow::response response;
            EndpointAuthHelper helper(server.helper.GetWebApp(), request, response);
            helper.Initialize();
            helper.GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
                crow::response refusal;
                EXPECT_EQ(helper.IsSupportSession(transaction), isSupport);
                EXPECT_EQ(helper.RequireNotSupport(transaction, refusal), !isSupport);
                EXPECT_EQ(refusal.code, isSupport ? 403 : 200);
                const auto save = [&] {
                    helper.GetSecretsHelper()->AddSecret(transaction, "stripe_secret_key", "x");
                };
                if (isSupport) {
                    EXPECT_THROW(save(), Console::SupportCannotChange);
                } else {
                    EXPECT_NO_THROW(save());
                }
                const Json::Value name = Json::Value::FromText(R"({"first_name":"A"})");
                using Write = EndpointAuthHelper::TableWrite;
                EXPECT_TRUE(helper.RequireSupportRule(
                    transaction, "people", Write::Update, "id", "0", &name, refusal));
                EXPECT_EQ(helper.RequireSupportRule(
                    transaction, "roles", Write::Delete, "id", "0", nullptr, refusal), !isSupport);
                // Support's own row is nobody's to change.
                EXPECT_EQ(helper.RequireSupportRule(transaction, "people", Write::Update, "email",
                    TableHelpers::kSupportPersonEmail, &name, refusal), false);
            });
        };
        server.SignInAdmin("one", "owner@example.com");
        check(false);
        server.OpenAsSupport("one");
        check(true);
        server.As("");
        check(false);
    });
}

} // namespace
