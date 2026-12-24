#include "endpoints/live_endpoint_test_support.h"

#include <memory>

#include "business_logic/auth/cookie_manager_test_util.h"
#include "business_logic/auth/server_config.h"
#include "endpoints/csrf_guard.h"
#include "endpoints/live_signals.h"
#include "util/secrets/secrets_helper_test_util.h"
#include "util/thread_pool.h"

namespace LiveTest {

namespace {

crow::response Send(
    EndpointTestHelper& endpointHelper, crow::request& request, const std::string& guestViewKey) {
    if (!guestViewKey.empty()) {
        request.add_header(Endpoints::kGuestViewKeyHeader, guestViewKey);
    }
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

LogCapture::LogCapture()
    : originalOut_(std::cout.rdbuf(buffer_.rdbuf())),
      originalErr_(std::cerr.rdbuf(buffer_.rdbuf())) {}

LogCapture::~LogCapture() {
    std::cout.rdbuf(originalOut_);
    std::cerr.rdbuf(originalErr_);
}

crow::response Get(
    EndpointTestHelper& endpointHelper, const std::string& url,
    const std::string& guestViewKey, const std::string& ip) {
    crow::request request;
    request.method = crow::HTTPMethod::Get;
    request.raw_url = url;
    request.url = url.substr(0, url.find('?'));
    request.url_params = crow::query_string(url);
    request.remote_ip_address = ip;
    return Send(endpointHelper, request, guestViewKey);
}

crow::response Post(
    EndpointTestHelper& endpointHelper, const std::string& url, const std::string& body,
    const std::string& guestViewKey) {
    crow::request request;
    request.method = crow::HTTPMethod::Post;
    request.url = url;
    request.body = body;
    return Send(endpointHelper, request, guestViewKey);
}

bool PassesCsrfGuardWithoutToken(EndpointTestHelper& endpointHelper, const std::string& url) {
    auto& guard = endpointHelper.GetWebApp().GetApp().get_middleware<Endpoints::CsrfGuard>();
    guard.SetEnabled(true);
    crow::request request;
    request.method = crow::HTTPMethod::Post;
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

std::string IdBody(std::string_view field, int64_t id, const std::string& more) {
    return "{\"" + std::string(field) + "\":" + std::to_string(id) + more + "}";
}

SignedIn SignInAsMember(
    EndpointTestHelper& endpointHelper, Transaction& transaction, const std::string& email) {
    SignedIn person;
    person.personId = endpointHelper.SignInAsNewPerson(transaction, email);
    transaction.RunSqlStatement("UPDATE people SET first_name = $1 WHERE id = $2::bigint",
        email.substr(0, email.find('@')), std::to_string(person.personId));
    person.sessionToken = endpointHelper.GetCookieManagerTest()->GetCookies().at("session_token");
    return person;
}

SignedIn SignInAsHost(
    EndpointTestHelper& endpointHelper, Transaction& transaction, const std::string& email) {
    const SignedIn host = SignInAsMember(endpointHelper, transaction, email);
    endpointHelper.GrantPermissionToPerson(transaction, host.personId, "manage_videos");
    return host;
}

void SignInAgain(EndpointTestHelper& endpointHelper, const SignedIn& person) {
    Auth::CookieProperties properties;
    properties.path = "/";
    endpointHelper.GetCookieManagerTest()->SetCookie(
        "session_token", person.sessionToken, properties);
}

void SignOut(EndpointTestHelper& endpointHelper) {
    endpointHelper.GetCookieManagerTest()->ClearCookies();
}

void SetLivePageShown(EndpointTestHelper& endpointHelper, bool shown) {
    if (!endpointHelper.GetWebApp().GetService<Live::WatchRoutesGate>()) {
        endpointHelper.GetWebApp().SetService<Live::WatchRoutesGate>(
            std::make_shared<OpenWhenTheSettingSays>());
    }
    endpointHelper.GetSecretsHelper()->AddSecretTest(
        OpenWhenTheSettingSays::kSetting, shown ? "true" : "false");
}

}  // namespace LiveTest
