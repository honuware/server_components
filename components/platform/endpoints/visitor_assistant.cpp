#include "endpoints/visitor_assistant.h"

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "business_logic/assistant/assistant_limits.h"
#include "business_logic/assistant/assistant_retention.h"
#include "business_logic/assistant/assistant_settings.h"
#include "business_logic/assistant/engine/assistant_prompt.h"
#include "business_logic/assistant/engine/assistant_text.h"
#include "business_logic/assistant/engine/assistant_worker_pool.h"
#include "business_logic/assistant/visitor/assistant_visitor_conversation.h"
#include "business_logic/assistant/visitor/assistant_visitor_cookie.h"
#include "business_logic/assistant/visitor/assistant_visitor_tools.h"
#include "business_logic/auth/cookie_manager.h"
#include "business_logic/auth/proxy_trust.h"
#include "business_logic/auth/server_config.h"
#include "db_schema/assistant_tables.h"
#include "endpoints/deferred_response.h"
#include "endpoints/endpoint_auth_helper.h"
#include "endpoints/visitor_assistant_service.h"
#include "sql_util/table_helpers/assistant_conversations.h"
#include "sql_util/table_helpers/assistant_messages.h"
#include "sql_util/table_helpers/assistant_visitors.h"
#include "util/claude/raw_json.h"
#include "util/error_codes.h"
#include "util/error_response.h"

namespace Endpoints {

namespace {

using namespace Assistant;

constexpr size_t kLongestMessage = 2000;  // characters
constexpr size_t kLongestNote = 1000;
constexpr size_t kLargestBody = 64 * 1024;
constexpr std::string_view kCookiePath = "/api/visitor_assistant";

// ---- Answers ----

crow::response Coded(std::string_view type, std::string_view title, int status,
    std::string_view detail, const char* code, Json::JsonObject extensions = {}) {
    extensions["code"] = code;
    return ErrorResponse::Create(type, title, status, detail, extensions);
}

crow::response Unavailable() {
    return Coded(ErrorCodes::kNotAuthorized, "Not available", 403,
        "The helpdesk isn't available to you.", "assistant_unavailable");
}

crow::response Conflict(std::string_view detail, const char* code) {
    return Coded("conflict", "Conflict", 409, detail, code);
}

crow::response Busy() {
    return Coded(ErrorCodes::kServiceUnavailable, "Busy", 503, "Busy, try again in a moment.",
        "assistant_busy");
}

const char* LimitName(const TurnDecision& decision) {
    switch (decision.limit) {
    case Limit::None: return "none";
    case Limit::StillAnswering: return "still_answering";
    case Limit::PersonDay: return decision.wholeAddress ? "address_day" : "person_day";
    case Limit::PersonMonth: return decision.wholeAddress ? "address_month" : "person_month";
    case Limit::GroupMonth: return "group_month";
    case Limit::Allowance: return "allowance";
    case Limit::Budget: return "budget";
    }
    return "none";
}

Json::JsonObject LimitJson(const TurnDecision& decision) {
    Json::JsonObject json{{"limit", LimitName(decision)}};
    if (decision.resetsUs > 0) json["resets_us"] = decision.resetsUs;
    return json;
}

crow::response AtLimit(const TurnDecision& decision) {
    return Coded("assistant_limit", "Limit reached", 429, decision.message, "assistant_limit",
        LimitJson(decision));
}

crow::response JsonAnswer(Json::JsonObject json) {
    crow::response resp(200);
    resp.set_header("Content-Type", "application/json");
    resp.set_header("Cache-Control", "no-store");
    resp.body = Json::Value(std::move(json)).ToString();
    return resp;
}

crow::response ReplyAnswer(const TurnReply& reply) {
    if (reply.outcome == TurnReply::Outcome::Limited) return AtLimit(reply.limit);
    if (reply.outcome != TurnReply::Outcome::Answered) {
        return ErrorResponse::NotFound("There is no such conversation.");
    }
    Json::JsonObject json{
        {"conversation_id", reply.conversationId},
        {"new_conversation", reply.newConversation},
        {"conversation_over", reply.conversationOver},
        {"message_id", reply.messageId},
        {"text", reply.text},
        {"steps", Json::Value(reply.steps)},
        {"actions", Json::Value(reply.actions)},
        {"card", nullptr},  // a visitor has nothing to confirm
    };
    if (reply.messagesLeft) json["messages_left"] = *reply.messagesLeft;
    return JsonAnswer(std::move(json));
}

const std::string& Column(const KeyValueTable& row, std::string_view name) {
    return row.at(std::string(name));
}

const Json::Value* Member(const Json::Value& object, std::string_view key) {
    const Json::Value* found = nullptr;
    return object.HasChild(key, &found) ? found : nullptr;
}

// ---- Who is asking ----

struct Caller {
    std::shared_ptr<VisitorAssistant> visitors;
    AssistantSettings settings;
    std::string studioName;
    std::string timeZone;
    std::string signingKey;
    std::string addressKey;
    std::string cookieKey;   // empty: no cookie, or not one of this site's
    int64_t askerId = 0;     // 0: not a visitor yet
    bool noticeSeen = false;

    AssistantLimits Limits(EndpointAuthHelper& helper) const {
        return AssistantLimits(
            helper.GetDatabaseHelper(), settings, timeZone, helper.GetSecretsHelper());
    }
};

std::string CookieText(EndpointAuthHelper& helper) {
    const auto& cookies = helper.GetCookieManager()->GetCookies();
    const auto found = cookies.find(std::string(kVisitorCookieName));
    return found == cookies.end() ? "" : found->second;
}

enum class SignedIn { Refused, Welcome };

// Runs `answer` in one transaction, for someone the visitors' helpdesk is for.
void ForVisitor(EndpointAuthHelper& helper, const crow::request& req, crow::response& resp,
    const std::function<void(Transaction&, const Caller&)>& answer,
    SignedIn signedIn = SignedIn::Refused) {
    helper.GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
        const auto visitors = helper.GetService<VisitorAssistant>();
        const auto context = helper.GetService<AssistantContextProvider>();
        if (!visitors || !context
            || (signedIn == SignedIn::Refused && helper.GetSession().IsLoggedIn())) {
            resp = Unavailable();
            return;
        }
        Caller caller;
        caller.settings = LoadAssistantSettings(transaction, *helper.GetSecretsHelper());
        if (!caller.settings.For(Tier::Visitor).enabled) {
            resp = Unavailable();
            return;
        }
        caller.visitors = visitors;
        const AssistantContextProvider::Studio studio{
            transaction, helper.GetDatabaseHelper(), *helper.GetSecretsHelper()};
        caller.studioName = context->StudioName(studio);
        caller.timeZone = context->StudioTimeZone(studio);
        caller.signingKey = LoadVisitorSigningKey(transaction, *helper.GetSecretsHelper());
        caller.addressKey = VisitorAddressKey(caller.signingKey, Auth::ResolveClientIp(req));
        caller.cookieKey =
            ReadVisitorCookie(caller.signingKey, CookieText(helper)).value_or("");
        if (!caller.cookieKey.empty()) {
            TableHelpers::AssistantVisitors table(helper.GetDatabaseHelper());
            const KeyValueTable row = table.GetVisitorByKey(transaction, caller.cookieKey);
            if (!row.empty()) {
                const int64_t id = std::stoll(Column(row, DbSchema::kAssistantVisitorsId));
                caller.askerId = TableHelpers::AskerIdOfVisitor(id);
                caller.noticeSeen = Column(row, DbSchema::kAssistantVisitorsNoticeVersion)
                    == std::to_string(VisitorNoticeVersion(visitors->source));
                // The limits count where they are now.
                if (Column(row, DbSchema::kAssistantVisitorsAddressKey) != caller.addressKey) {
                    table.SetAddress(transaction, id, caller.addressKey);
                }
            }
        }
        answer(transaction, caller);
    });
}

// ForVisitor, once they have pressed Got it on the notice as it is now.
void ForVisitorWhoAgreed(EndpointAuthHelper& helper, const crow::request& req, crow::response& resp,
    const std::function<void(Transaction&, const Caller&)>& answer) {
    ForVisitor(helper, req, resp, [&](Transaction& transaction, const Caller& caller) {
        if (!caller.noticeSeen) {
            resp = Conflict("Read the notice and press Got it first.", "assistant_notice_required");
            return;
        }
        answer(transaction, caller);
    });
}

KeyValueTable OwnConversation(Transaction& transaction, EndpointAuthHelper& helper,
    const Caller& caller, int64_t conversationId) {
    KeyValueTable conversation = TableHelpers::AssistantConversations(helper.GetDatabaseHelper())
        .GetConversation(transaction, conversationId);
    if (caller.askerId == 0
        || (!conversation.empty()
            && Column(conversation, DbSchema::kAssistantConversationsPersonId)
                != StringFromInt(caller.askerId))) {
        conversation.clear();
    }
    return conversation;
}

// ---- The body ----

// The body as a JSON object, or std::nullopt with `resp` set. Only one sent as
// JSON: another site's form can't send that, and these routes have no CSRF
// token to tell it by.
std::optional<Json::Value> ReadBody(const crow::request& req, crow::response& resp) {
    const std::string type = StringToLower(req.get_header_value("Content-Type"));
    if (type.starts_with("application/json") && req.body.size() <= kLargestBody
        && Claude::IsJson(req.body)) {
        Json::Value body = Json::Value::FromText(req.body);
        if (body.HasChildren()) return body;
    }
    resp = ErrorResponse::BadRequest(
        "The body must be a JSON object of up to 64 KB, sent as application/json.");
    return std::nullopt;
}

// A whole number of the body's, or std::nullopt with `resp` set.
std::optional<int64_t> ReadNumber(
    const Json::Value& body, const char* key, const char* problem, crow::response& resp) {
    const Json::Value* number = Member(body, key);
    if (number != nullptr && number->Is<int64_t>()) return number->Get<int64_t>();
    resp = ErrorResponse::ValidationError(problem, key);
    return std::nullopt;
}

// What a visitor typed, as text the database takes whatever they typed.
std::string TypedText(const crow::request& req, std::string_view key) {
    const auto raw = Claude::RawMember(req.body, key);
    return raw ? Claude::StringFromJson(*raw).value_or("") : "";
}

// ---- Turns ----

VisitorTurns MakeTurns(EndpointAuthHelper& helper, const crow::request& req, const Caller& caller) {
    TurnRunner::Parts parts{
        .transactions = helper.GetTransactionProvider(),
        .database = helper.GetDatabaseHelper(),
        .secrets = helper.GetSecretsHelper(),
        .claude = helper.GetService<Claude::ClaudeClient>(),
        .prices = *helper.GetService<Claude::PriceTable>(),
        .context = MakeVisitorContext(helper.GetService<AssistantContextProvider>()),
    };
    parts.makeTools = [visitors = caller.visitors,
                          live = std::make_shared<const LiveRequest>(helper.App(), req),
                          // Its services stay for as long as the turn does.
                          resources = helper.GetTenantResources()](Transaction& transaction,
                          const AssistantPerson& visitor, std::shared_ptr<PageState> page) {
        return MakeVisitorTools(*visitors->parts.catalogs, std::move(page),
            visitors->parts.tools->MakeTools(transaction, live, visitor));
    };
    return VisitorTurns(std::move(parts),
        [visitors = caller.visitors, studioName = caller.studioName](
            const AssistantContextProvider::Studio& studio) {
            return VisitorTurns::Prompt{VisitorRulesText(studioName, visitors->handOff),
                visitors->parts.knowledge(studio),
                visitors->parts.sharedKnowledge ? visitors->parts.sharedKnowledge() : ""};
        },
        caller.askerId);
}

// ---- Routing ----

// `answer` returns whether it handed the response off.
void Handle(WebApp* webApp, const crow::request& req, crow::response& resp,
    const std::function<bool(EndpointAuthHelper&)>& answer) {
    try {
        EndpointAuthHelper helper(*webApp, req, resp);
        helper.Initialize();
        if (answer(helper)) return;
    } catch (const std::exception& e) {
        resp = ErrorResponse::InternalError(e.what());
    } catch (...) {
        resp = ErrorResponse::InternalError("visitor assistant: unknown exception");
    }
    resp.end();
}

using Handler = void (*)(EndpointAuthHelper&, const crow::request&, crow::response&);

class SetupRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        const auto run = [webApp](Handler handler) {
            return [webApp, handler](const crow::request& req, crow::response& resp) {
                Handle(webApp, req, resp, [&](EndpointAuthHelper& helper) {
                    handler(helper, req, resp);
                    return false;
                });
            };
        };
        CROW_ROUTE(webApp->GetApp(), "/api/visitor_assistant/status")
            .methods(crow::HTTPMethod::Get)(run(&GetVisitorAssistantStatus));
        CROW_ROUTE(webApp->GetApp(), "/api/visitor_assistant/routes")
            .methods(crow::HTTPMethod::Get)(run(&GetVisitorAssistantRoutes));
        CROW_ROUTE(webApp->GetApp(), "/api/visitor_assistant/notice")
            .methods(crow::HTTPMethod::Post)(run(&PostVisitorAssistantNotice));
        CROW_ROUTE(webApp->GetApp(), "/api/visitor_assistant/conversations")
            .methods(crow::HTTPMethod::Post)(run(&PostVisitorAssistantConversation));
        CROW_ROUTE(webApp->GetApp(), "/api/visitor_assistant/conversations/<int>")
            .methods(crow::HTTPMethod::Get)(
                [webApp](const crow::request& req, crow::response& resp, int64_t id) {
                    Handle(webApp, req, resp, [&](EndpointAuthHelper& helper) {
                        GetVisitorAssistantConversation(helper, req, resp, id);
                        return false;
                    });
                });
        CROW_ROUTE(webApp->GetApp(), "/api/visitor_assistant/messages")
            .methods(crow::HTTPMethod::Post)(
                [webApp](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, [&](EndpointAuthHelper& helper) {
                        return PostVisitorAssistantMessage(helper, req, resp);
                    });
                });
        CROW_ROUTE(webApp->GetApp(), "/api/visitor_assistant/feedback")
            .methods(crow::HTTPMethod::Post)(run(&PostVisitorAssistantFeedback));
        CROW_ROUTE(webApp->GetApp(), "/api/visitor_assistant/end")
            .methods(crow::HTTPMethod::Post)(run(&PostVisitorAssistantEnd));
    }
} g_setupRouting;

}  // namespace

void GetVisitorAssistantStatus(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp) {
    ForVisitor(helper, req, resp, [&](Transaction& transaction, const Caller& caller) {
        const AssistantSettings& settings = caller.settings;
        const int64_t retentionDays = VisitorRetentionDays(settings);
        const Claude::Source source = caller.visitors->source;
        Json::JsonObject json{
            {"available", true},
            {"display_name", settings.displayName},
            {"retention_days", retentionDays},
            {"share_flagged", settings.shareFlagged},
            {"notice", Json::Value(Json::JsonObject{
                {"needed", !caller.noticeSeen},
                {"version", VisitorNoticeVersion(source)},
                {"text", VisitorNoticeText(
                    settings.displayName, caller.studioName, retentionDays, source)},
            })},
            {"limit", nullptr},
        };
        const AssistantLimits limits = caller.Limits(helper);
        const TurnDecision decision = caller.askerId == 0
            ? limits.CheckAddress(transaction, caller.addressKey)
            : limits.Check(transaction, Tier::Visitor, caller.askerId);
        if (decision.Allowed()) {
            json["messages_left"] = decision.messagesLeft + 1;  // the next one included
        } else {
            Json::JsonObject limit = LimitJson(decision);
            limit["message"] = decision.message;
            json["limit"] = Json::Value(std::move(limit));
        }
        resp = JsonAnswer(std::move(json));
    });
    if (resp.code == 403) resp = JsonAnswer({{"available", false}});
}

void GetVisitorAssistantRoutes(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp) {
    ForVisitor(helper, req, resp, [&](Transaction&, const Caller& caller) {
        resp = crow::response(200);
        resp.set_header("Content-Type", "application/json");
        resp.body = caller.visitors->parts.catalogs->ToJson().ToString();
    });
}

void PostVisitorAssistantNotice(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp) {
    ForVisitor(helper, req, resp, [&](Transaction& transaction, const Caller& caller) {
        const std::optional<Json::Value> body = ReadBody(req, resp);
        if (!body) return;
        const std::optional<int64_t> read =
            ReadNumber(*body, "version", "Say which version of the notice was read.", resp);
        if (!read) return;
        const int version = VisitorNoticeVersion(caller.visitors->source);
        if (*read != version) {
            resp = Conflict("The notice has changed. Read the new one.", "assistant_notice_changed");
            return;
        }
        if (caller.askerId == 0) {
            const TurnDecision decision =
                caller.Limits(helper).CheckNewVisitor(transaction, caller.addressKey);
            if (!decision.Allowed()) {
                resp = AtLimit(decision);
                return;
            }
        }
        const std::string key = caller.cookieKey.empty() ? NewVisitorKey() : caller.cookieKey;
        TableHelpers::AssistantVisitors(helper.GetDatabaseHelper())
            .Acknowledge(transaction, key, caller.addressKey, version);
        Auth::CookieProperties cookie;
        cookie.path = kCookiePath;
        cookie.sameSite = Auth::CookieSameSitePolicy::Lax;
        cookie.httpOnly = true;
        cookie.secure = Auth::ServerConfig::GetInstance().IsProdMode();
        cookie.maxAgeInMicros = kVisitorCookieLifetimeUs;
        helper.GetCookieManager()->SetCookie(
            kVisitorCookieName, MakeVisitorCookie(caller.signingKey, key), cookie);
        resp = JsonAnswer({{"version", version}});
    });
}

void PostVisitorAssistantConversation(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp) {
    ForVisitorWhoAgreed(helper, req, resp, [&](Transaction& transaction, const Caller& caller) {
        if (!ReadBody(req, resp)) return;
        const TurnDecision decision =
            caller.Limits(helper).CheckNewConversation(transaction, caller.askerId);
        if (!decision.Allowed()) {
            resp = AtLimit(decision);
            return;
        }
        resp = JsonAnswer(
            {{"conversation_id", MakeTurns(helper, req, caller).StartConversation(transaction)}});
    });
}

void GetVisitorAssistantConversation(EndpointAuthHelper& helper, const crow::request& req,
    crow::response& resp, int64_t conversationId) {
    ForVisitor(helper, req, resp, [&](Transaction& transaction, const Caller& caller) {
        const KeyValueTable conversation =
            OwnConversation(transaction, helper, caller, conversationId);
        if (conversation.empty()) {
            resp = ErrorResponse::NotFound("There is no such conversation.");
            return;
        }
        Json::JsonArray messages;
        for (const KeyValueTable& row : TableHelpers::AssistantMessages(helper.GetDatabaseHelper())
                                            .GetMessages(transaction, conversationId)) {
            const std::string& text = Column(row, DbSchema::kAssistantMessagesDisplayText);
            if (text.empty()) continue;  // the opening, a notice, or only tools' results
            const auto feedback = row.find(std::string(DbSchema::kAssistantMessagesFeedback));
            messages.push_back(Json::Value(Json::JsonObject{
                {"id", static_cast<int64_t>(std::stoll(Column(row, DbSchema::kAssistantMessagesId)))},
                {"role", Column(row, DbSchema::kAssistantMessagesRole)},
                {"text", text},
                {"created_us", static_cast<int64_t>(
                    std::stoll(Column(row, DbSchema::kAssistantMessagesCreatedUs)))},
                {"feedback", feedback == row.end() || feedback->second.empty()
                    ? Json::Value(nullptr) : Json::Value(feedback->second)},
            }));
        }
        resp = JsonAnswer({
            {"conversation_id", conversationId},
            {"open", Column(conversation, DbSchema::kAssistantConversationsStatus)
                == DbSchema::kAssistantConversationsStatusOpen},
            {"messages", Json::Value(std::move(messages))},
            {"card", nullptr},
        });
    });
}

bool PostVisitorAssistantMessage(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp) {
    std::optional<VisitorTurns> turns;
    int64_t conversationId = 0;
    PageContext page;
    const std::string text = TypedText(req, "text");
    ForVisitorWhoAgreed(helper, req, resp, [&](Transaction& transaction, const Caller& caller) {
        const std::optional<Json::Value> body = ReadBody(req, resp);
        if (!body) return;
        if (IsBlank(text) || CharacterCount(text) > kLongestMessage) {
            resp = ErrorResponse::ValidationError("Write a message of 1 to 2,000 characters.", "text");
            return;
        }
        const std::optional<int64_t> id =
            ReadNumber(*body, "conversation_id", "Say which conversation it's for.", resp);
        if (!id) return;
        if (OwnConversation(transaction, helper, caller, *id).empty()) {
            resp = ErrorResponse::NotFound("There is no such conversation.");
            return;
        }
        // The turn decides, and counts, once a thread has it. This one spares
        // the queue, and a message that finds it full costs nothing.
        const TurnDecision decision =
            caller.Limits(helper).CheckMessage(transaction, Tier::Visitor, caller.askerId);
        if (!decision.Allowed()) {
            resp = AtLimit(decision);
            return;
        }
        if (const Json::Value* pageJson = Member(*body, "page")) {
            page = ReadPageContext(*pageJson, *caller.visitors->parts.catalogs);
        }
        conversationId = *id;
        turns = MakeTurns(helper, req, caller);
    });
    if (!turns) return false;

    auto deferred = std::make_shared<DeferredResponse>(req, resp);
    // From now, not from when a thread is free: the browser is waiting already.
    const auto deadline = std::chrono::steady_clock::now() + kLongestTurn;
    auto run = [deferred, turns = *turns, conversationId, text, page, deadline]() mutable {
        try {
            deferred->Finish(ReplyAnswer(turns.AnswerMessage(conversationId, text, page, deadline)));
        } catch (const std::exception& e) {
            deferred->Finish(ErrorResponse::InternalError(e.what()));
        } catch (...) {
            deferred->Finish(ErrorResponse::InternalError("visitor assistant turn: unknown exception"));
        }
    };
    if (!helper.GetService<AssistantWorkerPool>()->TrySubmit(
            std::move(run), [deferred] { deferred->Finish(Busy()); })) {
        deferred->Release();
        resp = Busy();
        return false;
    }
    return true;
}

void PostVisitorAssistantFeedback(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp) {
    ForVisitor(helper, req, resp, [&](Transaction& transaction, const Caller& caller) {
        const std::optional<Json::Value> body = ReadBody(req, resp);
        if (!body) return;
        const std::optional<int64_t> messageId =
            ReadNumber(*body, "message_id", "Say which reply it's about.", resp);
        if (!messageId) return;
        TableHelpers::AssistantMessages messages(helper.GetDatabaseHelper());
        const KeyValueTable message = messages.LookupMessage(transaction, *messageId);
        if (message.empty()
            || Column(message, DbSchema::kAssistantMessagesRole)
                != DbSchema::kAssistantMessagesRoleAssistant
            || OwnConversation(transaction, helper, caller,
                   std::stoll(Column(message, DbSchema::kAssistantMessagesConversationId))).empty()) {
            resp = ErrorResponse::NotFound("There is no such reply.");
            return;
        }
        const Json::Value* feedback = Member(*body, "feedback");
        const std::string thumb =
            feedback && feedback->Is<std::string>() ? feedback->Get<std::string>() : "";
        if (feedback == nullptr
            || (!feedback->IsNull() && thumb != DbSchema::kAssistantMessagesFeedbackUp
                && thumb != DbSchema::kAssistantMessagesFeedbackDown)) {
            resp = ErrorResponse::ValidationError("It must be up, down or null.", "feedback");
            return;
        }
        const std::string note = TypedText(req, "note");
        if (CharacterCount(note) > kLongestNote) {
            resp = ErrorResponse::ValidationError("Use up to 1,000 characters.", "note");
            return;
        }
        messages.SetFeedback(transaction, *messageId, thumb, note);
        resp = JsonAnswer({{"message_id", *messageId}, {"feedback", *feedback}});
    });
}

void PostVisitorAssistantEnd(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp) {
    ForVisitor(helper, req, resp, [&](Transaction& transaction, const Caller& caller) {
        if (!ReadBody(req, resp)) return;
        const int64_t ended = caller.askerId == 0 ? 0
            : TableHelpers::AssistantConversations(helper.GetDatabaseHelper())
                  .EndOpenConversations(transaction, caller.askerId);
        resp = JsonAnswer({{"ended", ended}});
    }, SignedIn::Welcome);
}

}  // namespace Endpoints
