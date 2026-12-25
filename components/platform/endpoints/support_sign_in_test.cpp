#include "endpoints/support_sign_in.h"

#include <string>

#include <gtest/gtest.h>

#include "endpoints/console_test_helper.h"
#include "sql_util/table_helpers/people.h"

namespace Endpoints {
namespace {

std::string TokenBody(const std::string& token) { return R"({"token":")" + token + "\"}"; }

TEST(SupportSignInTest, AnOperatorOpensAClientsSiteForAnHourAndSignsOut) {
    WithConsole("SupportSignIn", [](ConsoleDeployment& server) {
        // The owner's session on the same site is nothing to do with it.
        const std::string owner = server.SignInAdmin("one", "owner@example.com");
        const std::string support = server.OpenAsSupport("one");
        ASSERT_FALSE(support.empty());
        const auto& cookies = server.helper.GetCookieManagerTest()->GetCookieProperties();
        EXPECT_EQ(cookies.at("session_token").maxAgeInMicros, 3600LL * 1'000'000);
        EXPECT_EQ(cookies.at("csrft").maxAgeInMicros, 3600LL * 1'000'000);

        const std::string person = server.clientTxn.RunSqlStatementReturningOneValue(
            "SELECT person_id FROM sessions WHERE uuid = $1::uuid", support);
        EXPECT_TRUE(TableHelpers::People(server.clientDatabase).IsSupportPerson(
            server.clientTxn, std::stoll(person)));
        const auto kinds = [&] {
            return server.clientTxn.RunSqlStatementReturningOneValue(
                "SELECT string_agg(kind, ',' ORDER BY id) FROM auth_events "
                "WHERE person_id = $1::bigint", person);
        };
        EXPECT_EQ(kinds(), "support_session_started");
        EXPECT_EQ(server.Control("SELECT string_agg(kind, ',' ORDER BY id) FROM support_events"),
            "started");

        // Another operator's visit goes on when this one is signed out of.
        const std::string other = "11111111-2222-4333-8444-555555555555";
        server.clientTxn.RunSqlStatement("INSERT INTO sessions (person_id, uuid, expires_at) "
            "VALUES ($1::bigint, $2::uuid, now_us() + 60000000)", person, other);
        EXPECT_EQ(server.Post("one", "logout").code, 200);
        EXPECT_EQ(kinds(), "support_session_started,support_session_ended");
        EXPECT_EQ(server.Control("SELECT string_agg(kind, ',' ORDER BY id) FROM support_events"),
            "started,ended");
        EXPECT_EQ(server.clientTxn.RunSqlStatementReturningOneValue(
            "SELECT string_agg(uuid::text, ',') FROM sessions WHERE person_id = $1::bigint", person),
            other);
        EXPECT_EQ(server.clientTxn.RunSqlStatementReturningOneValue(
            "SELECT COUNT(*) FROM sessions WHERE uuid = $1::uuid", owner), "1");
    });
}

TEST(SupportSignInTest, ATokenUsedTwiceLateOrOnAnotherSiteIsRefused) {
    WithConsole("SupportTokens", [](ConsoleDeployment& server) {
        const std::string operatorSession = server.SignInOperator();
        const auto fresh = [&] {
            server.As(operatorSession);
            const std::string token = server.SupportToken("one");
            server.As("");
            return token;
        };
        const std::string used = fresh();
        EXPECT_EQ(server.Post("one", "support/sign_in", TokenBody(used)).code, 200);
        server.As("");
        const auto twice = server.Post("one", "support/sign_in", TokenBody(used));
        EXPECT_EQ(twice.code, 410);
        EXPECT_EQ(twice.Problem(), "support_link_used");

        const std::string late = fresh();
        server.platformTxn.RunSqlStatement(
            "UPDATE support_sign_ins SET expires_us = now_us() WHERE used_us IS NULL");
        const auto tooLate = server.Post("one", "support/sign_in", TokenBody(late));
        EXPECT_EQ(tooLate.code, 410);
        EXPECT_EQ(tooLate.Problem(), "support_link_expired");

        for (const char* elsewhere : {"two", "platform"}) {
            const std::string token = fresh();
            const auto reply = server.Post(elsewhere, "support/sign_in", TokenBody(token));
            EXPECT_EQ(reply.code, 404) << elsewhere;
            EXPECT_EQ(reply.Problem(), "support_link_unknown");
            EXPECT_EQ(server.Post("one", "support/sign_in", TokenBody(token)).Problem(),
                "support_link_used");
        }
        for (const std::string& body : {std::string(), std::string("{}"), TokenBody("guess")}) {
            EXPECT_EQ(server.Post("one", "support/sign_in", body).code, 404) << body;
        }
        EXPECT_TRUE(server.Session().empty()) << "no refusal signs anyone in";
        EXPECT_EQ(server.Control("SELECT COUNT(*) FROM support_events"), "1");
    });
}

TEST(SupportSignInTest, TheConsoleSaysWhatsWrongWithARequest) {
    WithConsole("SupportProblems", [](ConsoleDeployment& server) {
        server.SignInOperator();
        const auto ask = [&](const std::string& site, const std::string& reason) {
            return server.Post("platform", "platform/support_sign_ins",
                R"({"site_key":")" + site + R"(","reason":")" + reason + "\"}");
        };
        const std::string reason = "They asked about a refund";
        EXPECT_EQ(ask("one", "short").Problem(), "support_reason_needed");
        EXPECT_EQ(ask("nowhere", reason).Problem(), "unknown_site");
        EXPECT_EQ(ask("platform", reason).Problem(), "support_platform_site");
        const auto good = ask("one", reason);
        EXPECT_EQ(good.code, 200) << good.body;
        EXPECT_EQ(good.json["url"].Get<std::string>().rfind("http", 0), 0u);
        EXPECT_GT(good.json["expires_us"].Get<int64_t>(), Util::NowUs());
        server.platformTxn.RunSqlStatement("DELETE FROM tenant_domains");
        EXPECT_EQ(ask("one", reason).Problem(), "site_has_no_address");
    });
}

TEST(SupportSignInTest, AVisitThatCouldntStartIsRecordedAsEnded) {
    WithConsole("SupportFails", [](ConsoleDeployment& server) {
        server.SignInOperator();
        const std::string token = server.SupportToken("one");
        server.As("");
        server.clientTxn.RunSqlStatement("DELETE FROM role_assignments");
        server.clientTxn.RunSqlStatement("UPDATE roles SET name = 'other' WHERE name = 'admin'");
        EXPECT_EQ(server.Post("one", "support/sign_in", TokenBody(token)).code, 500);
        EXPECT_TRUE(server.Session().empty());
        EXPECT_EQ(server.Control("SELECT string_agg(kind, ',' ORDER BY id) FROM support_events"),
            "started,ended");
    });
}

TEST(SupportSignInTest, TheSitesAdministratorsSeeWhoOpenedItWhenAndWhy) {
    WithConsole("SupportVisits", [](ConsoleDeployment& server) {
        EXPECT_EQ(server.Get("one", "support/visits").code, 401);
        server.SignIn("one", "member@example.com");
        EXPECT_EQ(server.Get("one", "support/visits").code, 403);
        const std::string owner = server.SignInAdmin("one", "owner@example.com");
        const auto none = server.Get("one", "support/visits");
        ASSERT_EQ(none.code, 200) << none.body;
        EXPECT_TRUE(none.json["events"].GetArray().empty());
        EXPECT_FALSE(none.json["more"].Get<bool>());

        server.OpenAsSupport("one");
        EXPECT_EQ(server.Post("one", "logout").code, 200);
        server.As(owner);
        const auto seen = server.Get("one", "support/visits");
        ASSERT_EQ(seen.code, 200) << seen.body;
        const auto& events = seen.json["events"].GetArray();
        ASSERT_EQ(events.size(), 2u) << "and none of the site's other sign-ins";
        EXPECT_EQ(events[0]["kind"].Get<std::string>(), "ended");
        EXPECT_FALSE(events[0].HasChild("reason", nullptr));
        EXPECT_EQ(events[1]["kind"].Get<std::string>(), "started");
        EXPECT_EQ(events[1]["reason"].Get<std::string>(), "They asked about a refund");
        EXPECT_FALSE(events[1]["operator"].Get<std::string>().empty());
        EXPECT_GT(events[1]["until_us"].Get<int64_t>(), events[1]["when_us"].Get<int64_t>());
        EXPECT_FALSE(events[1].HasChild("ip", nullptr));
    });
}

TEST(SupportSignInTest, TheVisitsComeAPageAtATime) {
    WithConsole("SupportVisitPages", [](ConsoleDeployment& server) {
        server.SignInAdmin("one", "owner@example.com");
        server.clientTxn.RunSqlStatement(
            "INSERT INTO auth_events (kind, ip, user_agent, when_us, detail_json) "
            "SELECT 'support_session_ended', '', '', now_us(), '' FROM generate_series(1, 101)");
        const auto page = [&](const std::string& query) {
            crow::request request;
            request.method = crow::HTTPMethod::Get;
            request.url = "/api/support/visits";
            request.url_params = crow::query_string("?" + query);
            request.add_header(std::string(Tenancy::kSiteHeaderName), "one");
            crow::response response;
            server.helper.GetWebApp().GetApp().handle_full(request, response);
            return std::pair(response.code, Json::Value::FromText(response.body));
        };
        const auto [code, first] = page("");
        ASSERT_EQ(code, 200);
        ASSERT_EQ(first["events"].GetArray().size(), 100u);
        EXPECT_TRUE(first["more"].Get<bool>());
        const auto [nextCode, next] = page("before=" +
            std::to_string(first["events"].GetArray().back()["id"].Get<int64_t>()));
        ASSERT_EQ(nextCode, 200);
        EXPECT_EQ(next["events"].GetArray().size(), 1u);
        EXPECT_FALSE(next["more"].Get<bool>());
        for (const char* bad : {"before=x", "before=0", "before=-1", "before=1x"}) {
            EXPECT_EQ(page(bad).first, 400) << bad;
        }
    });
}

TEST(SupportSignInTest, ASupportSessionIsNoWayIntoTheConsoleOrAnotherSite) {
    WithConsole("SupportOneWay", [](ConsoleDeployment& server) {
        const std::string support = server.OpenAsSupport("one");
        EXPECT_EQ(server.Get("one", "platform/console").Problem(), "not_platform_site");
        EXPECT_EQ(server.Get("platform", "platform/console").code, 401);
        EXPECT_EQ(server.Post("one", "platform/support_sign_ins").Problem(), "not_platform_site");
    });
}

TEST(SupportSignInTest, WithoutTheControlDatabaseOrManySitesTheresNoSuchLink) {
    WithConsole("SupportUnavailable", [](ConsoleDeployment& server) {
        server.SignInOperator();
        const std::string token = server.SupportToken("one");
        server.helper.GetWebApp().SetService<Tenancy::ControlAccess>(nullptr);
        EXPECT_EQ(server.Post("one", "support/sign_in", TokenBody(token)).code, 404);
    });
}

}  // namespace
}  // namespace Endpoints
