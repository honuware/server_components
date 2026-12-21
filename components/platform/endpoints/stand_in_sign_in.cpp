#include "stand_in_sign_in.h"

#include <map>

#include "business_logic/auth/form_encoding.h"
#include "business_logic/auth/stand_in_identity_provider.h"
#include "util/error_response.h"

namespace Endpoints {
namespace {

const char* const kAuthorizeFields[] = {
    "client_id", "redirect_uri", "state", "nonce", "code_challenge", "code_challenge_method" };

std::string EscapeHtml(const std::string& text) {
    std::string escaped;
    for (char c : text) {
        switch (c) {
        case '&': escaped += "&amp;"; break;
        case '<': escaped += "&lt;"; break;
        case '>': escaped += "&gt;"; break;
        case '"': escaped += "&quot;"; break;
        case '\'': escaped += "&#39;"; break;
        default: escaped += c;
        }
    }
    return escaped;
}

std::string Query(const crow::request& req, const char* name) {
    const char* value = req.url_params.get(name);
    return value == nullptr ? "" : value;
}

std::map<std::string, std::string> AuthorizeParams(const crow::request& req) {
    std::map<std::string, std::string> params;
    for (const char* name : kAuthorizeFields) {
        params[name] = Query(req, name);
    }
    return params;
}

bool IsProvider(const std::string& provider) {
    return provider == "google" || provider == "microsoft";
}

void HandleAuthorize(
    WebApp* webApp, const crow::request& req, crow::response& resp, const std::string& provider) {
    EndpointAuthHelper endpointAuthHelper(*webApp, req, resp);
    endpointAuthHelper.InitializeTenantOnly();
    if (!endpointAuthHelper.GetService<Auth::StandInIdentityProvider>() || !IsProvider(provider)) {
        resp = ErrorResponse::NotFound();
        return;
    }
    std::string page =
        "<!doctype html><html><head><title>Stand-in sign-in</title></head><body>"
        "<h1>Stand-in " + EscapeHtml(provider) + " sign-in</h1>"
        "<p>This is a pretend " + EscapeHtml(provider) + " for tests and walkthroughs.</p>"
        "<form method=\"get\" action=\"" + Auth::StandInIdentityProvider::CompletePath(provider) + "\">";
    for (const auto& [name, value] : AuthorizeParams(req)) {
        page += "<input type=\"hidden\" name=\"" + name + "\" value=\"" + EscapeHtml(value) + "\">";
    }
    page +=
        "<p><label>Email <input name=\"email\" type=\"email\" required></label></p>"
        "<p><label>First name <input name=\"first_name\" value=\"Pat\"></label></p>"
        "<p><label>Last name <input name=\"last_name\" value=\"Tester\"></label></p>"
        "<p><label>Account id <input name=\"subject\"></label> (blank: made from the email)</p>"
        "<p><label>The provider vouches for the email "
        "<input name=\"verified\" type=\"checkbox\" value=\"1\" checked></label></p>"
        "<p><button type=\"submit\">Sign in</button></p>"
        "</form></body></html>";
    resp.code = 200;
    resp.set_header("Content-Type", "text/html; charset=utf-8");
    resp.write(page);
}

void HandleComplete(
    WebApp* webApp, const crow::request& req, crow::response& resp, const std::string& provider) {
    EndpointAuthHelper endpointAuthHelper(*webApp, req, resp);
    endpointAuthHelper.InitializeTenantOnly();
    auto standIn = endpointAuthHelper.GetService<Auth::StandInIdentityProvider>();
    if (!standIn || !IsProvider(provider)) {
        resp = ErrorResponse::NotFound();
        return;
    }
    Auth::StandInIdentity identity;
    identity.email = Query(req, "email");
    identity.firstName = Query(req, "first_name");
    identity.lastName = Query(req, "last_name");
    identity.subject = Query(req, "subject");
    if (identity.subject.empty()) {
        identity.subject = "stand-in-" + identity.email;
    }
    identity.emailVerified = Query(req, "verified") == "1";
    const std::string redirect = standIn->Complete(provider, AuthorizeParams(req), identity);
    if (redirect.empty()) {
        resp = ErrorResponse::BadRequest("The sign-in request was incomplete.");
        return;
    }
    resp.code = 302;
    resp.add_header("Location", redirect);
}

void HandleToken(
    WebApp* webApp, const crow::request& req, crow::response& resp, const std::string& provider) {
    EndpointAuthHelper endpointAuthHelper(*webApp, req, resp);
    endpointAuthHelper.InitializeTenantOnly();
    auto standIn = endpointAuthHelper.GetService<Auth::StandInIdentityProvider>();
    if (!standIn || !IsProvider(provider)) {
        resp = ErrorResponse::NotFound();
        return;
    }
    Http::HttpResponse answer = standIn->Token(provider, req.body);
    resp.code = answer.statusCode;
    resp.set_header("Content-Type", "application/json");
    resp.write(answer.body);
}

template <typename Handler>
void Guarded(WebApp* webApp, const crow::request& req, crow::response& resp, Handler handler) {
    try {
        handler();
    } catch (const std::exception&) {
        resp = ErrorResponse::NotFound();
    }
    (void)webApp;
    (void)req;
    resp.end();
}

class SetupRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/stand_in_idp/keys")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    Guarded(webApp, req, resp, [&]() {
                        EndpointAuthHelper helper(*webApp, req, resp);
                        helper.InitializeTenantOnly();
                        GetStandInKeys(helper, req, resp);
                    });
                });
        CROW_ROUTE(webApp->GetApp(), "/api/stand_in_idp/<string>/authorize")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp, const std::string& provider) {
                    Guarded(webApp, req, resp, [&]() { HandleAuthorize(webApp, req, resp, provider); });
                });
        CROW_ROUTE(webApp->GetApp(), "/api/stand_in_idp/<string>/complete")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp, const std::string& provider) {
                    Guarded(webApp, req, resp, [&]() { HandleComplete(webApp, req, resp, provider); });
                });
        CROW_ROUTE(webApp->GetApp(), "/api/stand_in_idp/<string>/token")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp, const std::string& provider) {
                    Guarded(webApp, req, resp, [&]() { HandleToken(webApp, req, resp, provider); });
                });
    }
} g_setupRouting;

}  // namespace

void GetStandInKeys(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request&,
    crow::response& resp) {
    auto standIn = endpointAuthHelper.GetService<Auth::StandInIdentityProvider>();
    if (!standIn) {
        resp = ErrorResponse::NotFound();
        return;
    }
    Http::HttpResponse answer = standIn->Keys();
    resp.code = answer.statusCode;
    resp.set_header("Content-Type", "application/json");
    resp.write(answer.body);
}

}  // namespace Endpoints
