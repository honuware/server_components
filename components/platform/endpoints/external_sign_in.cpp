#include "external_sign_in.h"

#include <map>
#include <mutex>

#include <pqxx/except>

#include "business_logic/auth/cookie_manager.h"
#include "business_logic/auth/external_login_linker.h"
#include "business_logic/auth/external_sign_in_helper.h"
#include "business_logic/auth/login_gate.h"
#include "business_logic/auth/person.h"
#include "business_logic/auth/proxy_trust.h"
#include "business_logic/auth/server_config.h"
#include "business_logic/auth/session.h"
#include "business_logic/tenancy/tenant_resolver.h"
#include "db_schema/auth_events.h"
#include "db_schema/login_attempts.h"
#include "endpoints/registration_hooks.h"
#include "sql_util/database_access/transaction_provider.h"
#include "sql_util/table_helpers/auth_events.h"
#include "sql_util/table_helpers/login_attempts.h"
#include "util/error_response.h"
#include "util/http/http_client.h"
#include "util/logging.h"
#include "util/thread_pool.h"

namespace Endpoints {
namespace {

constexpr int64_t kStateCookieMaxAgeMicros =
    Auth::ExternalSignInHelper::kStateLifetimeSeconds * 1000000LL;

// Where the binding cookie goes: bind sets it and finish reads it, both here.
constexpr const char* kExternalSignInCookiePath = "/api/external_sign_in";

std::string CookieValue(EndpointAuthHelper& endpointAuthHelper, const char* name) {
    Auth::CookieManagerPtr cookieManager = endpointAuthHelper.GetCookieManager();
    if (!cookieManager) return "";
    const auto& cookies = cookieManager->GetCookies();
    auto found = cookies.find(name);
    return found == cookies.end() ? "" : found->second;
}

// The one helper per server. An app registers its own at start-up through
// WebApp::SetService (tests do, to inject a test HttpClient and the
// stand-in); without one, a helper that talks to the real providers is made
// the first time it is wanted.
std::shared_ptr<Auth::ExternalSignInHelper> HelperFor(EndpointAuthHelper& endpointAuthHelper) {
    if (auto registered = endpointAuthHelper.GetService<Auth::ExternalSignInHelper>()) {
        return registered;
    }
    static std::mutex mutex;
    static std::map<const WebApp*, std::shared_ptr<Auth::ExternalSignInHelper>> fallback;
    std::lock_guard<std::mutex> lock(mutex);
    auto& slot = fallback[&endpointAuthHelper.App()];
    if (!slot) {
        slot = std::make_shared<Auth::ExternalSignInHelper>(
            Http::MakeHttpClient(),
            endpointAuthHelper.GetService<Auth::StandInIdentityProvider>());
    }
    return slot;
}

// This request's own site.
Auth::SignInSite OwnSite(EndpointAuthHelper& endpointAuthHelper) {
    return Auth::SignInSite{
        endpointAuthHelper.GetTenantContext().siteKey,
        endpointAuthHelper.GetTransactionProvider(),
        endpointAuthHelper.GetDatabaseHelper(),
        endpointAuthHelper.GetSecretsHelper() };
}

// Finds a studio by its site key, through the same resolver the request's own
// site came through. With no tenancy there is one site, this one.
Auth::StudioLookup MakeStudioLookup(EndpointAuthHelper& endpointAuthHelper) {
    std::shared_ptr<Tenancy::TenantResolver> resolver =
        endpointAuthHelper.App().GetTenantResolver();
    std::shared_ptr<Tenancy::TenantResourceRegistry> registry =
        endpointAuthHelper.App().GetTenantResourceRegistry();
    Auth::SignInSite own = OwnSite(endpointAuthHelper);
    return [resolver, registry, own](std::string_view siteKey) -> std::optional<Auth::SignInSite> {
        if (resolver && registry) {
            std::optional<Tenancy::TenantContext> context =
                resolver->Resolve(std::string(siteKey));
            if (!context || !Tenancy::IsServed(*context)) {
                return std::nullopt;
            }
            Tenancy::TenantResourcesPtr resources = registry->GetOrCreate(*context);
            if (!resources || !resources->databaseHelper ||
                !resources->transactionProvider || !resources->secretsHelper) {
                return std::nullopt;
            }
            return Auth::SignInSite{
                context->siteKey,
                resources->transactionProvider,
                *resources->databaseHelper,
                resources->secretsHelper };
        }
        if (own.siteKey.empty() || siteKey == own.siteKey) {
            return own;
        }
        return std::nullopt;
    };
}

std::string Query(const crow::request& req, const char* name) {
    const char* value = req.url_params.get(name);
    return value == nullptr ? "" : value;
}

void WriteJson(crow::response& resp, int code, const Json::JsonObject& body) {
    resp.code = code;
    resp.set_header("Content-Type", "application/json");
    resp.write(Json::Value(body).ToString());
}

// Write-behind record of a failed (or good) attempt for LoginGate's counts,
// as /api/login does. LAST in a transaction: this task uses the database.
void EnqueueAttemptRecord(
    EndpointAuthHelper& endpointAuthHelper,
    const std::string& ip,
    bool success) {
    auto provider = endpointAuthHelper.GetTransactionProvider();
    if (!provider) return;
    auto db = endpointAuthHelper.GetDatabaseHelper();
    ThreadPool::GetInstance().Queue([provider, db, ip, success]() {
        try {
            provider->RunInTransaction([&](Transaction& tx) {
                TableHelpers::LoginAttempts attempts(db);
                attempts.RecordAttempt(
                    tx, "", ip, std::string(DbSchema::kLoginAttemptsKindLogin), success);
            });
        } catch (...) {
            // Fire-and-forget: never crash the worker.
        }
    });
}

std::string ProviderDetail(const std::string& provider) {
    return Json::Value(Json::JsonObject{ {"provider", Json::Value(provider)} }).ToString();
}

// ---- routes ---------------------------------------------------------------

crow::response TemporarilyUnavailable(const std::exception& e) {
    return ErrorResponse::ServiceUnavailable(
        "Sign-in is temporarily unavailable. Please try again in a minute.", e.what());
}

template <typename Handler>
void RunHandler(WebApp* webApp, const crow::request& req, crow::response& resp, Handler handler) {
    try {
        EndpointAuthHelper endpointAuthHelper(*webApp, req, resp);
        endpointAuthHelper.Initialize();
        handler(endpointAuthHelper);
    }
    catch (const pqxx::failure& e) {
        resp = TemporarilyUnavailable(e);
    }
    catch (const Tenancy::TenantLookupUnavailable& e) {
        resp = TemporarilyUnavailable(e);
    }
    catch (const std::exception& e) {
        resp = ErrorResponse::InternalError(e.what());
    }
    resp.end();
}

class SetupRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/external_sign_in/providers")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    RunHandler(webApp, req, resp, [&](EndpointAuthHelper& helper) {
                        GetExternalSignInProviders(helper, req, resp);
                    });
                });
        CROW_ROUTE(webApp->GetApp(), "/api/external_sign_in/bind")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    RunHandler(webApp, req, resp, [&](EndpointAuthHelper& helper) {
                        BindExternalSignInBrowser(helper, req, resp);
                    });
                });
        CROW_ROUTE(webApp->GetApp(), "/api/external_sign_in/start")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    RunHandler(webApp, req, resp, [&](EndpointAuthHelper& helper) {
                        StartExternalSignIn(helper, req, resp);
                    });
                });
        CROW_ROUTE(webApp->GetApp(), "/api/external_sign_in/return")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp) {
                    RunHandler(webApp, req, resp, [&](EndpointAuthHelper& helper) {
                        ReturnFromExternalSignIn(helper, req, resp);
                    });
                });
        CROW_ROUTE(webApp->GetApp(), "/api/external_sign_in/finish")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    RunHandler(webApp, req, resp, [&](EndpointAuthHelper& helper) {
                        if (req.body.empty()) {
                            resp = ErrorResponse::BadRequest("No message body.");
                            return;
                        }
                        FinishExternalSignIn(helper, req, resp, Json::Value::FromText(req.body));
                    });
                });
    }
} g_setupRouting;

}  // namespace

void GetExternalSignInProviders(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request&,
    crow::response& resp) {
    std::vector<std::string> providers =
        HelperFor(endpointAuthHelper)->EnabledProviders(OwnSite(endpointAuthHelper));
    Json::JsonArray list;
    for (const std::string& provider : providers) {
        list.emplace_back(Json::Value(provider));
    }
    WriteJson(resp, 200, { {"providers", Json::Value(list)} });
}

void BindExternalSignInBrowser(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request&,
    crow::response& resp) {
    std::string binding =
        CookieValue(endpointAuthHelper, Auth::ExternalSignInHelper::kBrowserBindingCookieName);
    if (!Auth::IsWellFormedBrowserBinding(binding)) {
        binding = Auth::NewBrowserBinding();
    }
    Auth::CookieManagerPtr cookieManager = endpointAuthHelper.GetCookieManager();
    if (!cookieManager) {
        resp = ErrorResponse::InternalError("no cookie manager");
        return;
    }
    Auth::CookieProperties cookie;
    cookie.path = kExternalSignInCookiePath;
    // Lax: finish is this site's own page posting to it, which Lax allows,
    // while a POST from another site's page goes without it.
    cookie.sameSite = Auth::CookieSameSitePolicy::Lax;
    cookie.httpOnly = true;
    cookie.secure = Auth::ServerConfig::GetInstance().IsProdMode();
    cookie.maxAgeInMicros = Auth::ExternalSignInHelper::kBrowserBindingLifetimeUs;
    cookieManager->SetCookie(
        Auth::ExternalSignInHelper::kBrowserBindingCookieName, binding, cookie);
    resp.set_header("Cache-Control", "no-store");
    WriteJson(resp, 200, { {"binding", Json::Value(Auth::HashBrowserBinding(binding))} });
}

void StartExternalSignIn(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp) {
    Auth::ExternalSignInStart start = HelperFor(endpointAuthHelper)->Start(
        OwnSite(endpointAuthHelper),
        MakeStudioLookup(endpointAuthHelper),
        Query(req, "provider"),
        Query(req, "site"),
        Query(req, "binding"));
    if (!start.ok) {
        // Why goes to the log, never to the page: it would tell a stranger
        // which sites exist and what they have turned on.
        LogWarning() << "external sign-in start refused: " << start.error << "\n";
        resp = ErrorResponse::BadRequest("That sign-in is not available.");
        return;
    }
    Auth::CookieProperties cookie;
    cookie.path = "/api/external_sign_in";
    // Lax, not Strict: the provider sends the browser back with a top-level
    // GET, which Strict would leave the cookie off.
    cookie.sameSite = Auth::CookieSameSitePolicy::Lax;
    cookie.httpOnly = true;
    cookie.secure = Auth::ServerConfig::GetInstance().IsProdMode();
    cookie.maxAgeInMicros = kStateCookieMaxAgeMicros;
    endpointAuthHelper.GetCookieManager()->SetCookie(
        Auth::ExternalSignInHelper::kStateCookieName, start.stateCookie, cookie);
    resp.code = 302;
    resp.add_header("Location", start.redirectUrl);
    resp.set_header("Cache-Control", "no-store");
}

void ReturnFromExternalSignIn(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp) {
    std::string stateCookie;
    auto cookieManager = endpointAuthHelper.GetCookieManager();
    const auto& cookies = cookieManager->GetCookies();
    auto found = cookies.find(Auth::ExternalSignInHelper::kStateCookieName);
    if (found != cookies.end()) {
        stateCookie = found->second;
    }
    std::map<std::string, std::string> query;
    for (const char* name : { "state", "code", "error" }) {
        if (req.url_params.get(name) != nullptr) {
            query[name] = Query(req, name);
        }
    }
    Auth::ExternalSignInReturn result = HelperFor(endpointAuthHelper)->Return(
        OwnSite(endpointAuthHelper),
        MakeStudioLookup(endpointAuthHelper),
        stateCookie,
        query);
    if (!result.ok) {
        LogWarning() << "external sign-in return refused: " << result.error << "\n";
    }
    // The state cookie is good for one return.
    Auth::CookieProperties expire;
    expire.path = "/api/external_sign_in";
    expire.sameSite = Auth::CookieSameSitePolicy::Lax;
    expire.httpOnly = true;
    expire.secure = Auth::ServerConfig::GetInstance().IsProdMode();
    expire.maxAgeInMicros = 0;
    cookieManager->SetCookie(Auth::ExternalSignInHelper::kStateCookieName, "", expire);

    if (!result.studioKnown) {
        resp = ErrorResponse::BadRequest("That sign-in is not available.");
        return;
    }
    resp.code = 302;
    resp.add_header("Location", result.redirectUrl);
    // The address holds a one-time code: keep it out of caches and referrers.
    resp.set_header("Cache-Control", "no-store");
    resp.set_header("Referrer-Policy", "no-referrer");
}

void FinishExternalSignIn(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp,
    const Json::Value& message) {
    auto stringField = [&](std::string_view name) -> std::string {
        const Json::Value* value = nullptr;
        if (message.HasChild(name, &value) && value->Is<std::string>()) {
            return value->Get<std::string>();
        }
        return "";
    };
    bool remember = false;
    const Json::Value* rememberValue = nullptr;
    if (message.HasChild("remember", &rememberValue) && rememberValue->Is<bool>()) {
        remember = rememberValue->Get<bool>();
    }
    Auth::ExternalSignInRequest request;
    request.code = stringField("code");
    request.password = stringField("password");
    request.firstName = stringField("first_name");
    request.lastName = stringField("last_name");
    request.siteKey = endpointAuthHelper.GetTenantContext().siteKey;
    // Only read and passed on: the linker decides what a missing or wrong one means.
    request.browserBinding =
        CookieValue(endpointAuthHelper, Auth::ExternalSignInHelper::kBrowserBindingCookieName);
    if (request.code.empty()) {
        resp = ErrorResponse::BadRequest("A code is required.");
        return;
    }

    const std::string clientIp = Auth::ResolveClientIp(req);
    const std::string userAgent = req.get_header_value("User-Agent");
    auto secrets = endpointAuthHelper.GetSecretsHelper();
    auto databaseHelper = endpointAuthHelper.GetDatabaseHelper();

    endpointAuthHelper.GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
        // The per-address limit, as sign-in has: this is a way to guess codes
        // and passwords too. (No email: the code is what is being guessed.)
        Auth::LoginGate gate(databaseHelper);
        if (gate.CheckBeforeLogin(transaction, secrets, "", clientIp) !=
            Auth::LoginGateResult::Allow) {
            resp = ErrorResponse::TooManyAttempts();
            return;
        }

        std::shared_ptr<Auth::ExternalSignInPersonGuard> guard =
            endpointAuthHelper.GetService<Auth::ExternalSignInPersonGuard>();
        Auth::ExternalLoginLinker linker(databaseHelper);
        Auth::ExternalSignInResult result = linker.Finish(
            transaction, secrets, endpointAuthHelper.GetMailHelper(), request,
            guard ? *guard : Auth::ExternalSignInPersonGuard{});

        TableHelpers::AuthEvents authEvents(databaseHelper);
        using Outcome = Auth::ExternalSignInOutcome;

        if (result.outcome == Outcome::InvalidCode || result.outcome == Outcome::Refused) {
            authEvents.RecordEvent(
                transaction, DbSchema::kAuthEventsKindLoginFailure, result.personId,
                clientIp, userAgent, ProviderDetail(result.provider));
            if (result.outcome == Outcome::InvalidCode) {
                resp = ErrorResponse::BadRequest(
                    "That sign-in has expired or was already used. Please start again.");
            } else {
                resp = ErrorResponse::InvalidCredentials();
            }
            EnqueueAttemptRecord(endpointAuthHelper, clientIp, /*success=*/false);
            return;
        }

        if (result.linkedNow) {
            authEvents.RecordEvent(
                transaction, DbSchema::kAuthEventsKindExternalLoginLinked, result.personId,
                clientIp, userAgent, ProviderDetail(result.provider));
        }
        if (result.newAccount) {
            // The app's post-registration step (for the waiver, say), best
            // effort, as /api/register does it.
            if (auto hook = endpointAuthHelper.GetService<PostRegisterHook>();
                hook && hook->onRegistered) {
                try {
                    hook->onRegistered(
                        endpointAuthHelper, transaction, result.personId, result.email);
                } catch (...) {
                    // Must never block the sign-in.
                }
            }
        }

        switch (result.outcome) {
        case Outcome::PasswordRequired:
            WriteJson(resp, 200, {
                {"status", Json::Value("password_required")},
                {"email", Json::Value(result.email)},
                {"provider", Json::Value(result.provider)} });
            return;
        case Outcome::NameRequired:
            WriteJson(resp, 200, {
                {"status", Json::Value("name_required")},
                {"email", Json::Value(result.email)},
                {"provider", Json::Value(result.provider)},
                {"first_name", Json::Value(result.firstName)},
                {"last_name", Json::Value(result.lastName)} });
            return;
        case Outcome::VerifyEmail:
            WriteJson(resp, 200, {
                {"status", Json::Value("verify_email")},
                {"email", Json::Value(result.email)} });
            return;
        case Outcome::SignedIn:
            break;
        default:
            resp = ErrorResponse::InvalidCredentials();
            return;
        }

        // Signed in: the session the same way /api/login makes it.
        Auth::PersonHelper personHelper(databaseHelper);
        std::string token;
        Auth::CookieManagerPtr cookieManager = endpointAuthHelper.GetCookieManager();
        if (!cookieManager ||
            !personHelper.CreateSessionToken(transaction, secrets, result.email, token)) {
            resp = ErrorResponse::InvalidCredentials();
            return;
        }
        endpointAuthHelper.GetSession().InitializeFromLogin(
            transaction, secrets, token, cookieManager, result.email, remember);

        authEvents.RecordEvent(
            transaction, DbSchema::kAuthEventsKindLoginSuccess, result.personId,
            clientIp, userAgent, ProviderDetail(result.provider));
        WriteJson(resp, 200, {
            {"status", Json::Value("signed_in")},
            {"new_account", Json::Value(result.newAccount)} });
        EnqueueAttemptRecord(endpointAuthHelper, clientIp, /*success=*/true);
    });
}

}  // namespace Endpoints
