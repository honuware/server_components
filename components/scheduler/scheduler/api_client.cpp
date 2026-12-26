#include "api_client.h"

#include <cctype>
#include <stdexcept>
#include <string>
#include <utility>

#include "util/json_value.h"
#include "util/logging.h"

namespace Scheduler {

namespace {

// Mirror the server's CsrfGuard (platform/endpoints/csrf_guard.cpp): a
// state-changing request must echo the csrft cookie in this header.
constexpr std::string_view kCsrfCookieName = "csrft";
constexpr std::string_view kCsrfHeaderName = "X-CSRF-Token";

// Trim leading/trailing ASCII whitespace.
std::string_view Trim(std::string_view s) {
    size_t start = 0;
    while (start < s.size() &&
           std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    size_t end = s.size();
    while (end > start &&
           std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(start, end - start);
}

// Case-insensitive string equality, ASCII only.
bool IEquals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

// The methods CsrfGuard checks.
bool IsStateChanging(std::string_view method) {
    return IEquals(method, "POST") || IEquals(method, "PUT") ||
           IEquals(method, "PATCH") || IEquals(method, "DELETE");
}

}  // namespace

ApiClient::ApiClient(
    Http::HttpClientPtr httpClient,
    std::string baseUrl,
    std::vector<std::pair<std::string, std::string>> loginHeaders)
    : httpClient_(std::move(httpClient)),
      baseUrl_(std::move(baseUrl)),
      loginHeaders_(std::move(loginHeaders)) {
    // Strip a trailing slash so BuildUrl() doesn't emit "//path".
    while (!baseUrl_.empty() && baseUrl_.back() == '/') {
        baseUrl_.pop_back();
    }
}

bool ApiClient::Login(std::string_view email, std::string_view password) {
    return SignIn(email, password).statusCode == 200;
}

Http::HttpResponse ApiClient::SignIn(
    std::string_view emailView, std::string_view passwordView) {
    // Copy BEFORE assigning the members. CallEndpoint calls
    // SignIn(email_, password_), so these views can point into the members'
    // own buffers, and assigning email_ frees the buffer its view reads. Until
    // Finishing website Phase 4.4 the re-login read freed memory and sent a
    // garbled email, so the helper could never recover from an expired
    // session (any address longer than the 15-character small-string buffer,
    // such as scheduler@knottyyoga.local).
    const std::string email(emailView);
    const std::string password(passwordView);
    email_ = email;
    password_ = password;

    Json::Value loginBody(Json::JsonObject{
        {"email", Json::Value(email)},
        {"password", Json::Value(password)},
        {"remember", Json::Value(false)}
    });

    Http::HttpRequest request;
    request.url = BuildUrl("/api/login");
    request.method = "POST";
    request.body = loginBody.ToString();
    request.headers["Content-Type"] = "application/json";
    // Deployment/tenant headers (e.g. X-Honuware-Site, X-Origin-Secret). Applied
    // after Content-Type so a caller could override it, mirroring ExecuteOnce.
    // Without the site header a control-mode server rejects /api/login before it
    // ever checks credentials, so these must ride on the login request itself.
    for (const auto& [name, value] : loginHeaders_) {
        request.headers[name] = value;
    }
    // Login itself doesn't need stored cookies, but if the server rotates
    // the session by issuing a new cookie on a subsequent login, we still
    // want to forget the old one first.
    cookies_.clear();

    Http::HttpResponse response = httpClient_->Execute(request);
    if (response.statusCode == 200) {
        HarvestSetCookies(response);
        LogInfo() << "[api_client] event=login_success email=" << email
                  << " status=" << response.statusCode
                  << " cookies=" << cookies_.size() << "\n";
        return response;
    }
    LogError() << "[api_client] event=login_failure email=" << email
               << " status=" << response.statusCode << "\n";
    return response;
}

Http::HttpResponse ApiClient::CallEndpoint(
    std::string_view method,
    std::string_view path,
    std::string_view body,
    const std::vector<std::pair<std::string, std::string>>& extraHeaders) {

    // No cookies means the last sign-in failed. Sign in before asking: without
    // the csrft cookie a POST is answered 403, never the 401 handled below.
    bool signedInForThisCall = false;
    if (cookies_.empty() && HasCredentials()) {
        LogInfo() << "[api_client] event=reauth_required path=" << path
                  << " method=" << method << " reason=no_session\n";
        Http::HttpResponse signInResponse = SignIn(email_, password_);
        if (signInResponse.statusCode != 200) {
            LogError() << "[api_client] event=reauth_failed path=" << path
                       << " method=" << method << "\n";
            return signInResponse;
        }
        signedInForThisCall = true;
    }

    Http::HttpResponse response = ExecuteOnce(method, path, body, extraHeaders);

    // Retry once on 401, but only if we have credentials we can re-use and
    // haven't just used them.
    if (response.statusCode == 401 && HasCredentials() && !signedInForThisCall) {
        LogInfo() << "[api_client] event=reauth_required path=" << path
                  << " method=" << method << "\n";
        cookies_.clear();
        if (Login(email_, password_)) {
            response = ExecuteOnce(method, path, body, extraHeaders);
        } else {
            LogError() << "[api_client] event=reauth_failed path=" << path
                       << " method=" << method << "\n";
        }
    }

    return response;
}

Http::HttpResponse ApiClient::ExecuteOnce(
    std::string_view method,
    std::string_view path,
    std::string_view body,
    const std::vector<std::pair<std::string, std::string>>& extraHeaders) const {

    Http::HttpRequest request;
    request.url = BuildUrl(path);
    request.method = std::string(method);
    request.body = std::string(body);
    if (!body.empty()) {
        request.headers["Content-Type"] = "application/json";
    }
    std::string cookieHeader = BuildCookieHeader();
    if (!cookieHeader.empty()) {
        request.headers["Cookie"] = cookieHeader;
    }
    if (IsStateChanging(method)) {
        auto csrft = cookies_.find(std::string(kCsrfCookieName));
        if (csrft != cookies_.end()) {
            request.headers[std::string(kCsrfHeaderName)] = csrft->second;
        }
    }
    // Per-job headers are applied last so a job can override an engine-set
    // header (e.g. supply its own Content-Type) if it ever needs to.
    for (const auto& [name, value] : extraHeaders) {
        request.headers[name] = value;
    }
    return httpClient_->Execute(request);
}

bool ApiClient::HasCookie(std::string_view name) const {
    return cookies_.find(std::string(name)) != cookies_.end();
}

std::string ApiClient::GetCookieValue(std::string_view name) const {
    auto it = cookies_.find(std::string(name));
    if (it == cookies_.end()) return "";
    return it->second;
}

std::string ApiClient::BuildUrl(std::string_view path) const {
    if (path.empty() || path.front() != '/') {
        return baseUrl_ + "/" + std::string(path);
    }
    return baseUrl_ + std::string(path);
}

void ApiClient::StoreSetCookie(std::string_view setCookieValue) {
    // Crow emits "name=value; Path=/; HttpOnly; SameSite=None". We only
    // want the first segment.
    size_t semicolon = setCookieValue.find(';');
    std::string_view nameValue = (semicolon == std::string_view::npos)
        ? setCookieValue
        : setCookieValue.substr(0, semicolon);

    nameValue = Trim(nameValue);
    size_t eq = nameValue.find('=');
    if (eq == std::string_view::npos || eq == 0) {
        // No '=' or empty name — ignore malformed entries instead of throwing,
        // since the helper deals with one trusted origin and we'd rather
        // surface the resulting auth failure on the next request than crash.
        return;
    }
    std::string name(Trim(nameValue.substr(0, eq)));
    std::string value(Trim(nameValue.substr(eq + 1)));
    if (name.empty()) return;
    cookies_[name] = value;
}

std::string ApiClient::BuildCookieHeader() const {
    std::string out;
    for (const auto& [name, value] : cookies_) {
        if (!out.empty()) out += "; ";
        out += name;
        out += "=";
        out += value;
    }
    return out;
}

void ApiClient::HarvestSetCookies(const Http::HttpResponse& response) {
    // The header map first, then setCookies in order: setCookies repeats the
    // map's entry when both are filled, and the last occurrence of a name
    // must win.
    for (const auto& [key, value] : response.headers) {
        if (IEquals(key, "Set-Cookie")) {
            StoreSetCookie(value);
        }
    }
    for (const auto& value : response.setCookies) {
        StoreSetCookie(value);
    }
}

}  // namespace Scheduler
