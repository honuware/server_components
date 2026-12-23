#include "endpoints/platform_requests.h"

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/assistant/engine/assistant_engine_test_util.h"
#include "business_logic/auth/cookie_manager_test_util.h"
#include "business_logic/tenancy/platform_site.h"
#include "business_logic/tenancy/tenant_header.h"
#include "business_logic/tenancy/tenant_resolver.h"
#include "business_logic/tenancy/tenant_resources.h"
#include "db_schema/platform_requests.h"
#include "db_schema/roles.h"
#include "db_schema/tenants.h"
#include "endpoints/endpoint_test_helper.h"
#include "sql_util/table_helpers/platform_requests.h"
#include "sql_util/table_helpers/role_assignments.h"
#include "sql_util/table_helpers/roles.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/global_database_test_support.h"
#include "test/src/util/test_transaction_provider.h"
#include "util/json_value.h"
#include "util/mail/mail_helper_test_util.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"
#include "util/thread_pool.h"

namespace Endpoints {
namespace {

using ::testing::HasSubstr;
using ::testing::Not;

constexpr const char* kQuestion = R"({"kind":"question","words":"Can I close for a day?","page":"Classes"})";
constexpr const char* kFeature = R"({"kind":"feature_request","words":"Dark mode, please"})";

// HONUWARE_PLATFORM_SITE_KEY for one test, then as it was.
class PlatformSiteKey {
public:
    explicit PlatformSiteKey(const char* value) {
        if (const char* before = std::getenv(Tenancy::kPlatformSiteKeyEnvVar)) before_ = before;
        Set(value);
    }
    PlatformSiteKey(const PlatformSiteKey&) = delete;
    PlatformSiteKey& operator=(const PlatformSiteKey&) = delete;
    ~PlatformSiteKey() { Set(before_ ? before_->c_str() : ""); }

    // Empty is the same as unset.
    static void Set(const char* value) {
#ifdef _WIN32
        _putenv_s(Tenancy::kPlatformSiteKeyEnvVar, value);
#else
        setenv(Tenancy::kPlatformSiteKeyEnvVar, value, 1);
#endif
    }

private:
    std::optional<std::string> before_;
};

// A site with a single connection: opening a second transaction inside the first
// would wait for itself for ever, so here it throws.
class OneConnection : public TransactionProvider {
public:
    explicit OneConnection(Transaction& transaction)
        : inner_(MakeTestTransactionProvider(transaction)) {}
    void RunInTransaction(DatabaseFunc databaseFunc) override {
        if (open_) throw std::logic_error("a second transaction on the one connection");
        open_ = true;
        try {
            inner_->RunInTransaction(std::move(databaseFunc));
        } catch (...) {
            open_ = false;
            throw;
        }
        open_ = false;
    }

private:
    TransactionProviderPtr inner_;
    bool open_ = false;
};

class Sites : public Tenancy::TenantResolver {
public:
    std::optional<Tenancy::TenantContext> Resolve(std::string_view siteKey) override {
        const auto found = sites.find(std::string(siteKey));
        return found == sites.end() ? std::nullopt : std::optional(found->second);
    }
    void Invalidate(std::string_view) override {}
    void InvalidateAll() override {}

    std::map<std::string, Tenancy::TenantContext> sites;
};

struct Reply {
    int code = 0;
    std::string body;
    Json::Value json;
};

// Two studios, "one" and "two", and the platform's own site, "platform", in a
// database of its own.
struct Deployment {
    Deployment(Transaction& studioTransaction, Transaction& platformTransaction,
        TestDatabaseUtil& studioDb, DatabaseHelper platformDb)
        : studioTxn(studioTransaction), platformTxn(platformTransaction),
          helper(studioTransaction, studioDb), database(studioDb.GetDatabaseHelper()),
          sites(std::make_shared<Sites>()) {
        int64_t id = 0;
        for (const char* key : {"one", "two", "platform"}) {
            Tenancy::TenantContext context;
            context.tenantId = ++id;
            context.siteKey = key;
            context.status = std::string(DbSchema::kTenantStatusActive);
            sites->sites[key] = context;
        }
        const auto connection = std::make_shared<OneConnection>(studioTxn);
        const auto platformConnection = std::make_shared<OneConnection>(platformTxn);
        helper.GetSecretsHelper()->AddSecretTest(Secrets::kMailSenderName, "Studio One");
        helper.GetSecretsHelper()->AddSecretTest(Secrets::kMailSenderAddress, "studio@example.com");
        platformSecrets->AddSecretTest(Secrets::kMailSenderName, "The Platform");
        platformSecrets->AddSecretTest(Secrets::kMailSenderAddress, "platform@example.com");
        helper.GetWebApp().SetTenantResourceRegistry(std::make_shared<Tenancy::TenantResourceRegistry>(
            [this, connection, platformConnection, platformDb](const Tenancy::TenantContext& context) {
                const bool platform = context.siteKey == "platform";
                auto resources = std::make_shared<Tenancy::TenantResources>();
                resources->context = context;
                resources->databaseHelper = platform ? platformDb : database;
                resources->transactionProvider = platform ? platformConnection : connection;
                resources->secretsHelper = platform ? platformSecrets : helper.GetSecretsHelper();
                resources->mailHelper = platform ? platformMail : helper.GetMailHelper();
                return resources;
            }));
        helper.GetWebApp().SetTenantResolver(sites, Tenancy::TenancyMode::Control);
        // Says who is staff.
        helper.GetWebApp().SetService<Assistant::AssistantContextProvider>(
            std::make_shared<Assistant::Test::SiteContext>());
    }

    std::string SignIn(Transaction& transaction, const std::string& email) {
        person = helper.SignInAsNewPerson(transaction, email);
        return helper.GetCookieManagerTest()->GetCookies().at("session_token");
    }
    std::string SignInAdmin(Transaction& transaction, const std::string& email) {
        const std::string session = SignIn(transaction, email);
        TableHelpers::RoleAssignments(database).AddRoleAssignment(transaction, person,
            std::stoll(TableHelpers::Roles(database).GetRole(transaction, DbSchema::kRoleNameAdmin)
                           .at("id")));
        return session;
    }
    std::string SignInStaff(const std::string& email) {
        const std::string session = SignIn(studioTxn, email);
        helper.GrantPermissionToPerson(studioTxn, person, "staff_access");
        return session;
    }
    void As(const std::string& session) {
        helper.GetCookieManagerTest()->SetCookie("session_token", session, {});
    }

    Reply Send(crow::HTTPMethod method, const std::string& site, const std::string& path,
        const std::string& body, const std::string& query) {
        crow::request request;
        request.method = method;
        request.url = path;
        request.body = body;
        if (!query.empty()) request.url_params = crow::query_string(query);
        request.add_header(std::string(Tenancy::kSiteHeaderName), site);
        crow::response response;
        helper.GetWebApp().GetApp().handle_full(request, response);
        ThreadPool::Shutdown();  // the emails
        return {response.code, response.body, Json::Value::FromText(response.body)};
    }
    Reply Post(const std::string& site, const std::string& path, const std::string& body = "{}") {
        return Send(crow::HTTPMethod::Post, site, "/api/" + path, body, "");
    }
    Reply Get(const std::string& site, const std::string& path, const std::string& query = "") {
        return Send(crow::HTTPMethod::Get, site, "/api/" + path, "", query);
    }
    // Asks from a studio, and gives the request's address on the platform's site.
    std::string Ask(const std::string& site, const char* body) {
        const Reply reply = Post(site, "assistant/platform_requests", body);
        EXPECT_EQ(reply.code, 200) << reply.body;
        return "platform/requests/" + std::to_string(reply.json["id"].Get<int64_t>());
    }

    Transaction& studioTxn;
    Transaction& platformTxn;
    EndpointTestHelper helper;
    DatabaseHelper database;
    std::shared_ptr<Sites> sites;
    Secrets::Test::SecretsHelperTestPtr platformSecrets = Secrets::Test::MakeTestSecretsHelper();
    Mail::Test::TestMailHelperPtr platformMail = Mail::Test::MakeTestMailHelper();
    int64_t person = 0;
};

void WithDeployment(const char* name, const std::function<void(Deployment&)>& test) {
    const PlatformSiteKey platformSite("platform");
    auto& support = GlobalDatabaseTestSupport::GetInstance();
    DatabaseHelper platformDb =
        support.EnsureNamedDatabase("test_honuware_tenant_b", support.GetDatabaseInfo());
    TestDatabaseUtil studioDb;
    studioDb.RunInTransaction(name, [&](Transaction& studioTxn) {
        platformDb.RunInTransaction(name, [&](Transaction& platformTxn) {
            Deployment deployment(studioTxn, platformTxn, studioDb, platformDb);
            test(deployment);
        });
    });
}

// Every table's rows, as one hash each.
std::map<std::string, std::string> Contents(Transaction& transaction) {
    std::map<std::string, std::string> contents;
    for (const std::string& table :
        GlobalDatabaseTestSupport::GetInstance().GetDatabaseInfo().GetAllTables()) {
        contents[table] = transaction.RunSqlStatementReturningOneValue(
            "SELECT COUNT(*) || md5(COALESCE(string_agg(t::text, '|' ORDER BY t::text), '')) FROM "
            + table + " t");
    }
    return contents;
}

TEST(PlatformRequestsEndpointTest, ARequestReachesThePlatformsListAndNothingElseThereChanges) {
    WithDeployment("PlatformRequestsWrite", [](Deployment& site) {
        const std::string admin = site.SignInAdmin(site.platformTxn, "boss@example.com");
        site.SignInStaff("sam@example.com");
        const auto platformBefore = Contents(site.platformTxn);
        const auto studioBefore = Contents(site.studioTxn);

        const Reply sent = site.Post("one", "assistant/platform_requests", kQuestion);
        ASSERT_EQ(sent.code, 200) << sent.body;
        EXPECT_EQ(sent.json["status"].Get<std::string>(), "new");

        EXPECT_EQ(Contents(site.studioTxn), studioBefore) << "nothing is kept at the studio";
        auto platformAfter = Contents(site.platformTxn);
        EXPECT_NE(platformAfter["platform_requests"], platformBefore.at("platform_requests"));
        platformAfter["platform_requests"] = platformBefore.at("platform_requests");
        EXPECT_EQ(platformAfter, platformBefore);

        site.As(admin);
        const Reply list = site.Get("platform", "platform/requests");
        ASSERT_EQ(list.code, 200) << list.body;
        ASSERT_EQ(list.json["requests"].GetArray().size(), 1u);
        const Json::Value& request = list.json["requests"][0];
        EXPECT_EQ(request["site_key"].Get<std::string>(), "one");
        EXPECT_EQ(request["studio_name"].Get<std::string>(), "Studio One");
        EXPECT_EQ(request["sender_name"].Get<std::string>(), "Signed In");
        EXPECT_EQ(request["sender_role"].Get<std::string>(), "staff");
        EXPECT_EQ(request["kind"].Get<std::string>(), "question");
        EXPECT_EQ(request["words"].Get<std::string>(), "Can I close for a day?");
        EXPECT_EQ(request["page"].Get<std::string>(), "Classes");
        EXPECT_GT(request["created_us"].Get<int64_t>(), 0);
        EXPECT_TRUE(request["answer"].IsNull());
        EXPECT_TRUE(request["answered_us"].IsNull());
        EXPECT_THAT(list.body, Not(HasSubstr("sam@example.com")));
    });
}

TEST(PlatformRequestsEndpointTest, AStudioSeesOnlyItsOwn) {
    WithDeployment("PlatformRequestsOwn", [](Deployment& site) {
        site.SignInAdmin(site.studioTxn, "owner@example.com");
        site.Ask("one", kQuestion);
        site.Ask("two", kFeature);
        const Reply one = site.Get("one", "assistant/platform_requests");
        ASSERT_EQ(one.code, 200) << one.body;
        ASSERT_EQ(one.json["requests"].GetArray().size(), 1u);
        EXPECT_EQ(one.json["requests"][0]["words"].Get<std::string>(), "Can I close for a day?");
        EXPECT_EQ(one.json["requests"][0]["sender_role"].Get<std::string>(), "admin");
        EXPECT_FALSE(one.json["more"].Get<bool>());
        const Reply two = site.Get("two", "assistant/platform_requests");
        ASSERT_EQ(two.json["requests"].GetArray().size(), 1u);
        EXPECT_EQ(two.json["requests"][0]["words"].Get<std::string>(), "Dark mode, please");

        // Only a studio's admins see the list, though its staff may write.
        site.SignInStaff("sam@example.com");
        EXPECT_EQ(site.Get("one", "assistant/platform_requests").code, 403);
        EXPECT_EQ(site.Post("one", "assistant/platform_requests", kQuestion).code, 200);
    });
}

TEST(PlatformRequestsEndpointTest, MembersAndTheSignedOutCantWrite) {
    WithDeployment("PlatformRequestsMembers", [](Deployment& site) {
        site.SignIn(site.studioTxn, "member@example.com");
        EXPECT_EQ(site.Post("one", "assistant/platform_requests", kQuestion).code, 403);
        EXPECT_EQ(site.Get("one", "assistant/platform_requests").code, 403);
        site.helper.GetCookieManagerTest()->ClearCookies();
        EXPECT_EQ(site.Post("one", "assistant/platform_requests", kQuestion).code, 401);
        EXPECT_EQ(site.Get("one", "assistant/platform_requests").code, 401);
        EXPECT_EQ(site.platformTxn.RunSqlStatementReturningOneValue(
                      "SELECT COUNT(*) FROM platform_requests"), "0");
    });
}

TEST(PlatformRequestsEndpointTest, ABadRequestIsRefused) {
    WithDeployment("PlatformRequestsBad", [](Deployment& site) {
        site.SignInStaff("sam@example.com");
        for (const std::string& body : {std::string("{}"), std::string("[]"), std::string("words"),
                 std::string(R"({"kind":"complaint","words":"a"})"),
                 std::string(R"({"kind":"question"})"),
                 std::string(R"({"kind":"question","words":"  "})"),
                 std::string(R"({"kind":"question","words":7})"),
                 R"({"kind":"question","words":")" + std::string(4001, 'a') + R"("})",
                 R"({"kind":"question","words":"a","page":")" + std::string(201, 'a') + R"("})"}) {
            EXPECT_EQ(site.Post("one", "assistant/platform_requests", body).code, 400)
                << body.substr(0, 60);
        }
        EXPECT_EQ(site.Post("one", "assistant/platform_requests",
                      R"({"kind":"question","words":")" + std::string(4000, 'a') + R"("})").code, 200);
    });
}

TEST(PlatformRequestsEndpointTest, OnlyThePlatformSitesAdminsAnswer) {
    WithDeployment("PlatformRequestsWho", [](Deployment& site) {
        const std::string owner = site.SignInAdmin(site.studioTxn, "owner@example.com");
        const std::string request = site.Ask("one", kQuestion);
        const auto refused = [&](const std::string& at, int code) {
            EXPECT_EQ(site.Get(at, "platform/requests").code, code);
            for (const char* action : {"/reply", "/approve", "/decline"}) {
                const Reply reply =
                    site.Post(at, request + action, R"({"answer":"Yes","reason":"No"})");
                EXPECT_EQ(reply.code, code) << action << " " << reply.body;
            }
        };
        refused("one", 403);
        EXPECT_THAT(site.Get("one", "platform/requests").body, HasSubstr("not_platform_site"));
        refused("platform", 401);  // a studio's session is nobody's there
        site.SignIn(site.platformTxn, "someone@example.com");
        refused("platform", 403);
        site.helper.GetCookieManagerTest()->ClearCookies();
        refused("platform", 401);
        EXPECT_TRUE(site.platformMail->GetMessages().empty());

        site.SignInAdmin(site.platformTxn, "boss@example.com");
        EXPECT_EQ(site.Post("platform", request + "/reply", R"({"answer":"Yes"})").code, 200);
    });
}

TEST(PlatformRequestsEndpointTest, EachAnswerIsKeptAndEmailsTheSenderOnce) {
    WithDeployment("PlatformRequestsAnswers", [](Deployment& site) {
        const std::string owner = site.SignInAdmin(site.studioTxn, "owner@example.com");
        const std::string question = site.Ask("one", kQuestion);
        const std::string wanted = site.Ask("one", kFeature);
        const std::string unwanted = site.Ask("one", kFeature);
        site.SignInAdmin(site.platformTxn, "boss@example.com");
        const auto& mails = site.platformMail->GetMessages();

        const Reply replied =
            site.Post("platform", question + "/reply", R"({"answer":"Open Closures."})");
        ASSERT_EQ(replied.code, 200) << replied.body;
        EXPECT_EQ(replied.json["status"].Get<std::string>(), "answered");
        EXPECT_EQ(replied.json["answer"].Get<std::string>(), "Open Closures.");
        EXPECT_GT(replied.json["answered_us"].Get<int64_t>(), 0);
        ASSERT_EQ(mails.size(), 1u);
        EXPECT_EQ(mails[0].GetFrom().address, "platform@example.com");
        EXPECT_EQ(mails[0].GetTo()[0].address, "owner@example.com");
        EXPECT_THAT(mails[0].GetBodyText(), HasSubstr("Open Closures."));

        // Declining needs its reason.
        for (const char* body : {"{}", R"({"reason":" "})", R"({"reason":null})"}) {
            EXPECT_EQ(site.Post("platform", unwanted + "/decline", body).code, 400) << body;
        }
        EXPECT_EQ(site.Post("platform", unwanted + "/decline",
                      R"({"reason":")" + std::string(4001, 'a') + R"("})").code, 400);
        EXPECT_EQ(mails.size(), 1u);
        EXPECT_EQ(site.Post("platform", unwanted + "/decline", R"({"reason":"Too few ask."})").code, 200);
        ASSERT_EQ(mails.size(), 2u);
        EXPECT_THAT(mails[1].GetBodyText(), HasSubstr("Too few ask."));

        const Reply approved = site.Post("platform", wanted + "/approve");
        EXPECT_EQ(approved.json["status"].Get<std::string>(), "approved") << approved.body;
        ASSERT_EQ(mails.size(), 3u);
        EXPECT_THAT(mails[2].GetSubject(), HasSubstr("approved"));

        // Once each: a second answer changes nothing and emails nobody.
        for (const std::string& again : {question + "/reply", wanted + "/approve", wanted + "/decline"}) {
            const Reply reply = site.Post("platform", again, R"({"answer":"No","reason":"No"})");
            EXPECT_EQ(reply.code, 409) << again;
            EXPECT_THAT(reply.body, HasSubstr("platform_request_answered"));
        }
        EXPECT_EQ(mails.size(), 3u);
        EXPECT_TRUE(site.helper.GetMailHelper()->GetMessages().empty()) << "never the studio's mail";

        // And the studio sees where each one stands.
        site.As(owner);
        const Reply list = site.Get("one", "assistant/platform_requests");
        ASSERT_EQ(list.json["requests"].GetArray().size(), 3u);
        EXPECT_EQ(list.json["requests"][0]["answer"].Get<std::string>(), "Too few ask.");
        EXPECT_EQ(list.json["requests"][1]["status"].Get<std::string>(), "approved");
        EXPECT_EQ(list.json["requests"][2]["status"].Get<std::string>(), "answered");
    });
}

TEST(PlatformRequestsEndpointTest, AQuestionIsRepliedToAndAFeatureRequestDecided) {
    WithDeployment("PlatformRequestsKinds", [](Deployment& site) {
        site.SignInAdmin(site.studioTxn, "owner@example.com");
        const std::string question = site.Ask("one", kQuestion);
        const std::string feature = site.Ask("one", kFeature);
        site.SignInAdmin(site.platformTxn, "boss@example.com");
        EXPECT_EQ(site.Post("platform", question + "/approve").code, 400);
        EXPECT_EQ(site.Post("platform", question + "/decline", R"({"reason":"No"})").code, 400);
        EXPECT_EQ(site.Post("platform", feature + "/reply", R"({"answer":"Yes"})").code, 400);
        EXPECT_EQ(site.Post("platform", question + "/reply").code, 400) << "an empty reply";
        EXPECT_EQ(site.Post("platform", "platform/requests/999999/reply", R"({"answer":"Yes"})").code, 404);
        EXPECT_TRUE(site.platformMail->GetMessages().empty());
    });
}

TEST(PlatformRequestsEndpointTest, TheListsComeAPageAtATime) {
    WithDeployment("PlatformRequestsPages", [](Deployment& site) {
        TableHelpers::PlatformRequests requests(site.database);
        for (int i = 0; i < 101; ++i) {
            requests.AddRequest(site.platformTxn, {"one", "Studio One", "Sam", "staff",
                "sam@example.com", "question", std::to_string(i), ""});
        }
        const std::string owner = site.SignInAdmin(site.studioTxn, "owner@example.com");
        const std::string boss = site.SignInAdmin(site.platformTxn, "boss@example.com");
        const auto pages = [&](const std::string& at, const std::string& path) {
            const Reply first = site.Get(at, path);
            ASSERT_EQ(first.json["requests"].GetArray().size(), 100u) << first.body;
            EXPECT_TRUE(first.json["more"].Get<bool>());
            EXPECT_EQ(first.json["requests"][0]["words"].Get<std::string>(), "100");
            const int64_t last = first.json["requests"][99]["id"].Get<int64_t>();
            const Reply second = site.Get(at, path, "?before=" + std::to_string(last));
            ASSERT_EQ(second.json["requests"].GetArray().size(), 1u) << second.body;
            EXPECT_FALSE(second.json["more"].Get<bool>());
            EXPECT_EQ(second.json["requests"][0]["words"].Get<std::string>(), "0");
            for (const char* bad : {"?before=x", "?before=0", "?before=1x", "?before=-1"}) {
                EXPECT_EQ(site.Get(at, path, bad).code, 400) << bad;
            }
        };
        pages("platform", "platform/requests");
        site.As(owner);
        pages("one", "assistant/platform_requests");
    });
}

TEST(PlatformRequestsEndpointTest, APlatformSiteThatIsntThereIsNeverReplacedByAnother) {
    WithDeployment("PlatformRequestsNoSite", [](Deployment& site) {
        site.SignInAdmin(site.studioTxn, "owner@example.com");
        const auto unreachable = [&] {
            const Reply sent = site.Post("one", "assistant/platform_requests", kQuestion);
            EXPECT_EQ(sent.code, 503) << sent.body;
            EXPECT_THAT(sent.body, HasSubstr("platform_unavailable"));
            EXPECT_EQ(site.Get("one", "assistant/platform_requests").code, 503);
        };
        site.sites->sites["platform"].status = std::string(DbSchema::kTenantStatusSuspended);
        unreachable();
        site.sites->sites.erase("platform");
        unreachable();
        for (Transaction* transaction : {&site.studioTxn, &site.platformTxn}) {
            EXPECT_EQ(transaction->RunSqlStatementReturningOneValue(
                          "SELECT COUNT(*) FROM platform_requests"), "0");
        }
    });
}

TEST(PlatformRequestsEndpointTest, WithNoPlatformSiteNamedEachSiteKeepsAndAnswersItsOwn) {
    WithDeployment("PlatformRequestsAlone", [](Deployment& site) {
        PlatformSiteKey::Set("");
        site.SignInAdmin(site.studioTxn, "owner@example.com");
        const std::string request = site.Ask("one", kQuestion);
        EXPECT_EQ(site.platformTxn.RunSqlStatementReturningOneValue(
                      "SELECT COUNT(*) FROM platform_requests"), "0");
        EXPECT_EQ(site.Get("one", "platform/requests").json["requests"].GetArray().size(), 1u);
        EXPECT_EQ(site.Get("one", "assistant/platform_requests").json["requests"].GetArray().size(), 1u);
        EXPECT_EQ(site.Post("one", request + "/reply", R"({"answer":"Yes"})").code, 200);
        EXPECT_EQ(site.helper.GetMailHelper()->GetMessages().size(), 1u);
    });
}

// People's words and an address: not even an admin reads them with the generic
// routes, which take only the tables on the lists.
TEST(PlatformRequestsEndpointTest, TheGenericRoutesDontReadTheTable) {
    WithDeployment("PlatformRequestsGeneric", [](Deployment& site) {
        site.SignInAdmin(site.platformTxn, "boss@example.com");
        const Reply rows = site.Get("platform", "get_table_rows/platform_requests");
        EXPECT_EQ(rows.code, 400);
        EXPECT_THAT(rows.body, HasSubstr("not an allowed table"));
    });
}

}  // namespace
}  // namespace Endpoints
