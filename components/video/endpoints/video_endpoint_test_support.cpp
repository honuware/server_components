#include "endpoints/video_endpoint_test_support.h"

#include "business_logic/auth/cookie_manager_test_util.h"
#include "business_logic/auth/server_config.h"
#include "db_schema/roles.h"
#include "endpoints/csrf_guard.h"
#include "sql_util/table_helpers/role_assignments.h"
#include "sql_util/table_helpers/roles.h"
#include "sql_util/table_helpers/video_sources.h"
#include "sql_util/table_helpers/video_table_test_support.h"
#include "util/thread_pool.h"

namespace VideoTest {

namespace {

crow::response Send(EndpointTestHelper& endpointHelper, crow::request& request) {
    crow::response response;
    endpointHelper.GetWebApp().GetApp().handle_full(request, response);
    ThreadPool::GetInstance().Shutdown();
    return response;
}

}  // namespace

ServerConfigScope::ServerConfigScope() {
    Auth::ServerConfig::Shutdown();
    Auth::ServerConfig::InitializeTestMode();
}

ServerConfigScope::~ServerConfigScope() {
    Auth::ServerConfig::Shutdown();
}

crow::response Get(EndpointTestHelper& endpointHelper, const std::string& url) {
    crow::request request;
    request.method = crow::HTTPMethod::Get;
    request.raw_url = url;
    request.url = url.substr(0, url.find('?'));
    request.url_params = crow::query_string(url);
    return Send(endpointHelper, request);
}

crow::response Post(
    EndpointTestHelper& endpointHelper, const std::string& url, const std::string& body,
    const std::string& ip) {
    crow::request request;
    request.method = crow::HTTPMethod::Post;
    request.url = url;
    request.body = body;
    request.remote_ip_address = ip;
    return Send(endpointHelper, request);
}

bool PassesCsrfGuardWithoutToken(
    EndpointTestHelper& endpointHelper, crow::HTTPMethod method, const std::string& url) {
    auto& guard = endpointHelper.GetWebApp().GetApp().get_middleware<Endpoints::CsrfGuard>();
    guard.SetEnabled(true);
    crow::request request;
    request.method = method;
    request.url = url;
    crow::response response;
    Endpoints::CsrfGuard::context context;
    guard.before_handle(request, response, context);
    guard.SetEnabled(false);
    return response.code != 403;
}

Json::Value Parse(const crow::response& response) {
    return Json::Value::FromText(response.body);
}

int64_t SignInAsManager(
    EndpointTestHelper& endpointHelper, Transaction& transaction, const std::string& email) {
    const int64_t personId = endpointHelper.SignInAsNewPerson(transaction, email);
    endpointHelper.GrantPermissionToPerson(transaction, personId, "manage_videos");
    return personId;
}

int64_t SignInAsAdmin(
    EndpointTestHelper& endpointHelper, Transaction& transaction, TestDatabaseUtil& testDb,
    const std::string& email) {
    const int64_t personId = endpointHelper.SignInAsNewPerson(transaction, email);
    DatabaseHelper db = testDb.GetDatabaseHelper();
    const int64_t roleId = std::stoll(TableHelpers::Roles(db)
        .GetRole(transaction, DbSchema::kRoleNameAdmin).at("id"));
    TableHelpers::RoleAssignments(db).AddRoleAssignment(transaction, personId, roleId);
    return personId;
}

void SignOut(EndpointTestHelper& endpointHelper) {
    endpointHelper.GetCookieManagerTest()->ClearCookies();
}

int64_t AddPlayableVideo(
    Transaction& transaction, TestDatabaseUtil& testDb, int64_t ownerPersonId,
    const std::string& title, const std::string& visibility, const std::string& status) {
    const int64_t videoId =
        AddVideo(transaction, testDb, ownerPersonId, title, status, visibility);
    TableHelpers::VideoSources sources(testDb.GetDatabaseHelper());
    sources.SetPrimary(transaction, videoId, sources.AddSource(transaction, {
        { "video_id", std::to_string(videoId) },
        { "provider", "youtube" },
        { "external_ref", "00123456789" },
    }));
    return videoId;
}

}  // namespace VideoTest
