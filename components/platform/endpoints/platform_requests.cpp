#include "endpoints/platform_requests.h"

#include <charconv>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "business_logic/assistant/engine/assistant_context.h"
#include "business_logic/assistant/engine/assistant_text.h"
#include "business_logic/platform_requests/platform_request_mail.h"
#include "business_logic/tenancy/platform_site.h"
#include "db_schema/people.h"
#include "db_schema/platform_requests.h"
#include "endpoints/endpoint_auth_helper.h"
#include "sql_util/table_helpers/people.h"
#include "sql_util/table_helpers/platform_requests.h"
#include "util/claude/raw_json.h"
#include "util/error_codes.h"
#include "util/error_response.h"
#include "util/logging.h"
#include "util/mail/mail_helper.h"
#include "util/mail/tenant_branding.h"
#include "util/thread_pool.h"

namespace Endpoints {

namespace {

constexpr size_t kLargestBody = 64 * 1024;
constexpr size_t kLongestText = 4000;  // characters: the words, a reply, a reason
constexpr size_t kLongestPage = 200;
constexpr int64_t kRequestsPerPage = 100;

crow::response JsonAnswer(Json::JsonObject json) {
    crow::response resp(200);
    resp.set_header("Content-Type", "application/json");
    resp.body = Json::Value(std::move(json)).ToString();
    return resp;
}

crow::response Coded(std::string_view type, std::string_view title, int status,
    std::string_view detail, const char* code) {
    return ErrorResponse::Create(type, title, status, detail, {{"code", code}});
}

const std::string& Column(const KeyValueTable& row, std::string_view name) {
    return row.at(std::string(name));
}

// ---- What a request sends ----

// The body as it stands when it's a JSON object ({} when there is none), or
// std::nullopt with `resp` set.
std::optional<std::string> ReadBody(const crow::request& req, crow::response& resp) {
    if (Assistant::IsBlank(req.body)) return "{}";
    if (req.body.size() <= kLargestBody && Claude::IsJson(req.body)
        && Json::Value::FromText(req.body).HasChildren()) {
        return req.body;
    }
    resp = ErrorResponse::BadRequest("The body must be a JSON object of up to 64 KB.");
    return std::nullopt;
}

// A member's text, as text the database takes whatever was typed. Empty when it
// is missing or isn't text.
std::string TextOf(const std::string& body, std::string_view key) {
    const auto raw = Claude::RawMember(body, key);
    return raw ? Claude::StringFromJson(*raw).value_or("") : "";
}

// ?before=, or 0. False for one that isn't an id.
bool ReadBefore(const crow::request& req, int64_t& before) {
    before = 0;
    const char* value = req.url_params.get("before");
    if (value == nullptr) return true;
    const std::string_view text(value);
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), before);
    return error == std::errc() && end == text.data() + text.size() && before > 0;
}

// ---- What a request looks like ----

Json::Value OrNull(const KeyValueTable& row, std::string_view name, bool number) {
    const auto found = row.find(std::string(name));
    if (found == row.end() || found->second.empty()) return Json::Value(nullptr);
    return number ? Json::Value(static_cast<int64_t>(std::stoll(found->second)))
                  : Json::Value(found->second);
}

Json::JsonObject RequestJson(const KeyValueTable& row, bool forPlatform) {
    Json::JsonObject json{
        {"id", static_cast<int64_t>(std::stoll(Column(row, DbSchema::kPlatformRequestsId)))},
        {"created_us", OrNull(row, DbSchema::kPlatformRequestsCreatedUs, /*number=*/true)},
        {"answer", OrNull(row, DbSchema::kPlatformRequestsAnswer, /*number=*/false)},
        {"answered_us", OrNull(row, DbSchema::kPlatformRequestsAnsweredUs, /*number=*/true)},
    };
    for (std::string_view name : {DbSchema::kPlatformRequestsKind, DbSchema::kPlatformRequestsWords,
             DbSchema::kPlatformRequestsPage, DbSchema::kPlatformRequestsSenderName,
             DbSchema::kPlatformRequestsSenderRole, DbSchema::kPlatformRequestsStatus}) {
        json[std::string(name)] = Column(row, name);
    }
    if (forPlatform) {
        for (std::string_view name :
            {DbSchema::kPlatformRequestsSiteKey, DbSchema::kPlatformRequestsStudioName}) {
            json[std::string(name)] = Column(row, name);
        }
    }
    return json;
}

// `rows` were asked for with one more than a page.
crow::response ListAnswer(const KeyValueTableArray& rows, bool forPlatform) {
    Json::JsonArray requests;
    for (const KeyValueTable& row : rows) {
        if (static_cast<int64_t>(requests.size()) == kRequestsPerPage) break;
        requests.push_back(Json::Value(RequestJson(row, forPlatform)));
    }
    const bool more = rows.size() > requests.size();
    return JsonAnswer({{"requests", Json::Value(std::move(requests))}, {"more", more}});
}

// ---- Who may ----

bool RequireAdmin(EndpointAuthHelper& helper, Transaction& transaction, crow::response& resp) {
    if (!helper.GetSession().IsLoggedIn()) {
        resp = ErrorResponse::NotAuthenticated("Login required");
        return false;
    }
    if (!helper.GetSession().IsAdmin(transaction)) {
        resp = ErrorResponse::NotAuthorized("Admin required");
        return false;
    }
    return true;
}

bool RequirePlatformAdmin(EndpointAuthHelper& helper, Transaction& transaction, crow::response& resp) {
    if (!RequireAdmin(helper, transaction, resp)) return false;
    if (!Tenancy::IsPlatformSite(
            Tenancy::ReadPlatformSiteKey(), helper.GetTenantContext().siteKey)) {
        resp = Coded(ErrorCodes::kNotAuthorized, "Not available", 403,
            "Only the platform's own site answers requests.", "not_platform_site");
        return false;
    }
    return true;
}

// ---- The platform's site ----

// Runs `use` in a transaction on the platform site's own database, wherever this
// request came to. Never call it with one open: they may be the same site, and a
// site may have a single connection.
void OnPlatformSite(EndpointAuthHelper& helper, crow::response& resp,
    const std::function<void(Transaction&, TableHelpers::PlatformRequests&)>& use) {
    const std::string platformKey = Tenancy::ReadPlatformSiteKey();
    if (Tenancy::IsPlatformSite(platformKey, helper.GetTenantContext().siteKey)) {
        TableHelpers::PlatformRequests requests(helper.GetDatabaseHelper());
        helper.GetTransactionProvider()->RunInTransaction(
            [&](Transaction& transaction) { use(transaction, requests); });
        return;
    }
    const Tenancy::TenantResourcesPtr platform = Tenancy::FindPlatformSite(platformKey,
        helper.App().GetTenantResolver().get(), helper.App().GetTenantResourceRegistry().get());
    if (!platform) {
        LogError() << "[platform_requests] event=no_platform_site site_key=\"" << platformKey
                   << "\" (HONUWARE_PLATFORM_SITE_KEY names no active site of this server)\n";
        resp = Coded(ErrorCodes::kServiceUnavailable, "Not available", 503,
            "The platform team can't be reached right now. Try again later.", "platform_unavailable");
        return;
    }
    TableHelpers::PlatformRequests requests(*platform->databaseHelper);
    platform->transactionProvider->RunInTransaction(
        [&](Transaction& transaction) { use(transaction, requests); });
}

// ---- The answers ----

struct Answer {
    std::string_view kind;
    std::string_view status;
    const char* field;    // the body's text; nullptr: it takes none
    const char* missing;  // what to say without it
    const char* otherKind;
};

void SendLater(EndpointAuthHelper& helper, const ::Mail::MailMessage& message, int64_t id) {
    const ::Mail::MailHelperPtr mail = helper.GetMailHelper();
    if (!mail) {
        LogError() << "[platform_requests] event=no_mail request=" << id << "\n";
        return;
    }
    // The answer is saved either way, and shows on the studio's page.
    ThreadPool::GetInstance().Queue([mail, message, id] {
        try {
            mail->SendMail(message);
        } catch (const std::exception& e) {
            LogError() << "[platform_requests] event=mail_failed request=" << id << " error=\""
                       << e.what() << "\"\n";
        } catch (...) {
            LogError() << "[platform_requests] event=mail_failed request=" << id << "\n";
        }
    });
}

void AnswerRequest(EndpointAuthHelper& helper, const crow::request& req, crow::response& resp,
    int64_t id, const Answer& answer) {
    std::optional<::Mail::MailMessage> message;
    helper.GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
        if (!RequirePlatformAdmin(helper, transaction, resp)) return;
        const std::optional<std::string> body = ReadBody(req, resp);
        if (!body) return;
        TableHelpers::PlatformRequests requests(helper.GetDatabaseHelper());
        const KeyValueTable before = requests.GetRequest(transaction, id);
        if (before.empty()) {
            resp = ErrorResponse::NotFound("There is no such request.");
            return;
        }
        if (Column(before, DbSchema::kPlatformRequestsKind) != answer.kind) {
            resp = ErrorResponse::ValidationError(answer.otherKind);
            return;
        }
        std::string text;
        if (answer.field != nullptr) {
            text = TextOf(*body, answer.field);
            if (Assistant::IsBlank(text)) {
                resp = ErrorResponse::ValidationError(answer.missing, answer.field);
                return;
            }
            if (Assistant::CharacterCount(text) > kLongestText) {
                resp = ErrorResponse::ValidationError("Use up to 4,000 characters.", answer.field);
                return;
            }
        }
        const KeyValueTable answered =
            requests.Answer(transaction, id, answer.kind, answer.status, text);
        if (answered.empty()) {
            resp = Coded("conflict", "Conflict", 409, "This was already answered.",
                "platform_request_answered");
            return;
        }
        message = PlatformRequests::MakeAnswerMail(
            ::Mail::LoadSenderAddress(*helper.GetSecretsHelper(), transaction), answered);
        resp = JsonAnswer(RequestJson(answered, /*forPlatform=*/true));
    });
    // Once it's committed: nobody hears of an answer that wasn't kept.
    if (message) SendLater(helper, *message, id);
}

// ---- Routing ----

void Handle(WebApp* webApp, const crow::request& req, crow::response& resp,
    const std::function<void(EndpointAuthHelper&)>& answer) {
    try {
        EndpointAuthHelper helper(*webApp, req, resp);
        helper.Initialize();
        answer(helper);
    } catch (const std::exception& e) {
        resp = ErrorResponse::InternalError(e.what());
    } catch (...) {
        resp = ErrorResponse::InternalError("platform requests: unknown exception");
    }
    resp.end();
}

class SetupRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/assistant/platform_requests")
            .methods(crow::HTTPMethod::Post)([=](const crow::request& req, crow::response& resp) {
                Handle(webApp, req, resp, [&](EndpointAuthHelper& helper) {
                    PostAssistantPlatformRequest(helper, req, resp);
                });
            });
        CROW_ROUTE(webApp->GetApp(), "/api/assistant/platform_requests")
            .methods(crow::HTTPMethod::Get)([=](const crow::request& req, crow::response& resp) {
                Handle(webApp, req, resp, [&](EndpointAuthHelper& helper) {
                    GetAssistantPlatformRequests(helper, req, resp);
                });
            });
        CROW_ROUTE(webApp->GetApp(), "/api/platform/requests")
            .methods(crow::HTTPMethod::Get)([=](const crow::request& req, crow::response& resp) {
                Handle(webApp, req, resp, [&](EndpointAuthHelper& helper) {
                    GetPlatformRequests(helper, req, resp);
                });
            });
        CROW_ROUTE(webApp->GetApp(), "/api/platform/requests/<int>/reply")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp, int64_t id) {
                    Handle(webApp, req, resp, [&](EndpointAuthHelper& helper) {
                        PostPlatformRequestReply(helper, req, resp, id);
                    });
                });
        CROW_ROUTE(webApp->GetApp(), "/api/platform/requests/<int>/approve")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp, int64_t id) {
                    Handle(webApp, req, resp, [&](EndpointAuthHelper& helper) {
                        PostPlatformRequestApprove(helper, req, resp, id);
                    });
                });
        CROW_ROUTE(webApp->GetApp(), "/api/platform/requests/<int>/decline")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp, int64_t id) {
                    Handle(webApp, req, resp, [&](EndpointAuthHelper& helper) {
                        PostPlatformRequestDecline(helper, req, resp, id);
                    });
                });
    }
} g_setupRouting;

}  // namespace

void PostAssistantPlatformRequest(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp) {
    std::optional<TableHelpers::NewPlatformRequest> request;
    helper.GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
        if (!helper.GetSession().IsLoggedIn()) {
            resp = ErrorResponse::NotAuthenticated("Login required");
            return;
        }
        // Which permissions make someone staff is the application's to say, and
        // it says so with the assistant. Without one, only admins are known.
        const auto context = helper.GetService<Assistant::AssistantContextProvider>();
        const int64_t personId = helper.GetSession().GetPersonId();
        const std::optional<Assistant::AssistantPerson> person = Assistant::LoadAssistantPerson(
            transaction, personId,
            context ? context->StaffPermissions() : std::vector<std::string>{});
        const bool admin = person && person->tier == Assistant::Tier::Admin;
        if (!admin && !(person && person->tier == Assistant::Tier::Staff)) {
            resp = ErrorResponse::NotAuthorized("Only the studio's staff can write to the platform team.");
            return;
        }
        const std::optional<std::string> body = ReadBody(req, resp);
        if (!body) return;
        TableHelpers::NewPlatformRequest read;
        read.kind = TextOf(*body, "kind");
        if (read.kind != DbSchema::kPlatformRequestsKindQuestion
            && read.kind != DbSchema::kPlatformRequestsKindFeatureRequest) {
            resp = ErrorResponse::ValidationError("It must be question or feature_request.", "kind");
            return;
        }
        read.words = TextOf(*body, "words");
        if (Assistant::IsBlank(read.words) || Assistant::CharacterCount(read.words) > kLongestText) {
            resp = ErrorResponse::ValidationError("Write 1 to 4,000 characters.", "words");
            return;
        }
        read.page = TextOf(*body, "page");
        if (Assistant::CharacterCount(read.page) > kLongestPage) {
            resp = ErrorResponse::ValidationError("Use up to 200 characters.", "page");
            return;
        }
        const KeyValueTable row =
            TableHelpers::People(helper.GetDatabaseHelper()).GetPersonById(transaction, personId);
        read.senderName = Column(row, DbSchema::kPeopleFirstName) + " "
            + Column(row, DbSchema::kPeopleLastName);
        read.senderEmail = Column(row, DbSchema::kPeopleEmail);
        read.senderRole = admin ? DbSchema::kPlatformRequestsSenderRoleAdmin
                                : DbSchema::kPlatformRequestsSenderRoleStaff;
        read.siteKey = helper.GetTenantContext().siteKey;
        read.studioName =
            ::Mail::LoadTenantBranding(*helper.GetSecretsHelper(), transaction).studioName;
        if (read.studioName.empty()) read.studioName = read.siteKey;
        request = std::move(read);
    });
    if (!request) return;
    OnPlatformSite(helper, resp,
        [&](Transaction& transaction, TableHelpers::PlatformRequests& requests) {
            const int64_t id = requests.AddRequest(transaction, *request);
            resp = JsonAnswer({{"id", id}, {"status", std::string(DbSchema::kPlatformRequestsStatusNew)}});
        });
}

void GetAssistantPlatformRequests(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp) {
    bool admitted = false;
    helper.GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
        admitted = RequireAdmin(helper, transaction, resp);
    });
    if (!admitted) return;
    int64_t before = 0;
    if (!ReadBefore(req, before)) {
        resp = ErrorResponse::ValidationError("It must be a request's id.", "before");
        return;
    }
    // The site the request came to, never one it names.
    const std::string siteKey = helper.GetTenantContext().siteKey;
    OnPlatformSite(helper, resp,
        [&](Transaction& transaction, TableHelpers::PlatformRequests& requests) {
            resp = ListAnswer(
                requests.GetRequestsFrom(transaction, siteKey, before, kRequestsPerPage + 1),
                /*forPlatform=*/false);
        });
}

void GetPlatformRequests(EndpointAuthHelper& helper, const crow::request& req, crow::response& resp) {
    helper.GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
        if (!RequirePlatformAdmin(helper, transaction, resp)) return;
        int64_t before = 0;
        if (!ReadBefore(req, before)) {
            resp = ErrorResponse::ValidationError("It must be a request's id.", "before");
            return;
        }
        resp = ListAnswer(TableHelpers::PlatformRequests(helper.GetDatabaseHelper())
                              .GetRequests(transaction, before, kRequestsPerPage + 1),
            /*forPlatform=*/true);
    });
}

void PostPlatformRequestReply(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp, int64_t id) {
    AnswerRequest(helper, req, resp, id,
        {DbSchema::kPlatformRequestsKindQuestion, DbSchema::kPlatformRequestsStatusAnswered, "answer",
            "Write the reply.", "Only a question gets a reply. Approve or decline this one."});
}

void PostPlatformRequestApprove(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp, int64_t id) {
    AnswerRequest(helper, req, resp, id,
        {DbSchema::kPlatformRequestsKindFeatureRequest, DbSchema::kPlatformRequestsStatusApproved,
            nullptr, nullptr, "Only a feature request is approved. Reply to this one."});
}

void PostPlatformRequestDecline(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp, int64_t id) {
    AnswerRequest(helper, req, resp, id,
        {DbSchema::kPlatformRequestsKindFeatureRequest, DbSchema::kPlatformRequestsStatusDeclined,
            "reason", "Say why: the reason is sent to them.",
            "Only a feature request is declined. Reply to this one."});
}

}  // namespace Endpoints
