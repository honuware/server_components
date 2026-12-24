#include "endpoints/assistant.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "business_logic/assistant/assistant_limits.h"
#include "business_logic/assistant/assistant_settings.h"
#include "business_logic/assistant/engine/assistant_prompt.h"
#include "business_logic/assistant/engine/assistant_text.h"
#include "business_logic/assistant/engine/assistant_turn_runner.h"
#include "business_logic/assistant/engine/assistant_worker_pool.h"
#include "db_schema/assistant_tables.h"
#include "endpoints/assistant_service.h"
#include "endpoints/deferred_response.h"
#include "endpoints/endpoint_auth_helper.h"
#include "sql_util/table_helpers/assistant_actions.h"
#include "sql_util/table_helpers/assistant_conversations.h"
#include "sql_util/table_helpers/assistant_messages.h"
#include "sql_util/table_helpers/assistant_notice_acknowledgements.h"
#include "util/claude/raw_json.h"
#include "util/error_codes.h"
#include "util/error_response.h"

namespace Endpoints {

namespace {

using namespace Assistant;

constexpr size_t kLongestMessage = 2000;  // characters
constexpr size_t kLongestNote = 1000;
constexpr size_t kLargestBody = 64 * 1024;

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

const char* LimitName(Limit limit) {
    switch (limit) {
    case Limit::None: return "none";
    case Limit::StillAnswering: return "still_answering";
    case Limit::PersonDay: return "person_day";
    case Limit::PersonMonth: return "person_month";
    case Limit::GroupMonth: return "group_month";
    case Limit::Allowance: return "allowance";
    case Limit::Budget: return "budget";
    }
    return "none";
}

Json::JsonObject LimitJson(const TurnDecision& decision) {
    Json::JsonObject json{{"limit", LimitName(decision.limit)}};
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
    resp.body = Json::Value(std::move(json)).ToString();
    return resp;
}

const std::string& Column(const KeyValueTable& row, std::string_view name) {
    return row.at(std::string(name));
}

const Json::Value* Member(const Json::Value& object, std::string_view key) {
    const Json::Value* found = nullptr;
    return object.HasChild(key, &found) ? found : nullptr;
}

// ---- Who may come in ----

struct Caller {
    AssistantPerson person;
    AssistantSettings settings;
    std::string studioName;
    std::string timeZone;
    Claude::Source source = Claude::Source::Off;  // where messages are sent
};

// The person asking, or std::nullopt with `resp` set: 401 signed out, 403 when
// the assistant isn't for them.
std::optional<Caller> Admit(
    Transaction& transaction, EndpointAuthHelper& helper, crow::response& resp) {
    if (!helper.GetSession().IsLoggedIn()) {
        resp = ErrorResponse::NotAuthenticated("Login required");
        return std::nullopt;
    }
    const auto context = helper.GetService<AssistantContextProvider>();
    if (helper.GetService<AssistantWorkerPool>() && context) {
        std::optional<AssistantPerson> person = LoadAssistantPerson(
            transaction, helper.GetSession().GetPersonId(), context->StaffPermissions());
        AssistantSettings settings = LoadAssistantSettings(transaction, *helper.GetSecretsHelper());
        if (person && settings.For(person->tier).enabled) {
            const AssistantContextProvider::Studio studio{
                transaction, helper.GetDatabaseHelper(), *helper.GetSecretsHelper()};
            return Caller{std::move(*person), std::move(settings), context->StudioName(studio),
                context->StudioTimeZone(studio), *helper.GetService<Claude::Source>()};
        }
    }
    resp = Unavailable();
    return std::nullopt;
}

// Runs `answer` for a person who may come in, in one transaction.
void ForCaller(EndpointAuthHelper& helper, crow::response& resp,
    const std::function<void(Transaction&, const Caller&)>& answer) {
    helper.GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
        if (const std::optional<Caller> caller = Admit(transaction, helper, resp)) {
            answer(transaction, *caller);
        }
    });
}

KeyValueTable OwnConversation(Transaction& transaction, EndpointAuthHelper& helper,
    const Caller& caller, int64_t conversationId) {
    KeyValueTable conversation = TableHelpers::AssistantConversations(helper.GetDatabaseHelper())
        .GetConversation(transaction, conversationId);
    if (!conversation.empty()
        && Column(conversation, DbSchema::kAssistantConversationsPersonId)
            != StringFromInt(caller.person.id)) {
        conversation.clear();
    }
    return conversation;
}

// ---- The body ----

// The body as a JSON object ({} when there is none), or std::nullopt with
// `resp` set.
std::optional<Json::Value> ReadBody(const crow::request& req, crow::response& resp) {
    if (IsBlank(req.body)) return Json::Value(Json::JsonObject{});
    if (req.body.size() <= kLargestBody && Claude::IsJson(req.body)) {
        Json::Value body = Json::Value::FromText(req.body);
        if (body.HasChildren()) return body;
    }
    resp = ErrorResponse::BadRequest("The body must be a JSON object of up to 64 KB.");
    return std::nullopt;
}

// What a person typed, as text the database takes whatever they typed.
std::string TypedText(const crow::request& req, std::string_view key) {
    const auto raw = Claude::RawMember(req.body, key);
    return raw ? Claude::StringFromJson(*raw).value_or("") : "";
}

// ---- Turns ----

// A site served by itself may have no key; its database's name tells it apart.
std::string StudioKey(EndpointAuthHelper& helper) {
    const std::string& siteKey = helper.GetTenantContext().siteKey;
    return siteKey.empty() ? helper.App().GetDatabaseName() : siteKey;
}

TurnRunner::Parts MakeParts(EndpointAuthHelper& helper, const crow::request& req) {
    TurnRunner::Parts parts{
        .transactions = helper.GetTransactionProvider(),
        .database = helper.GetDatabaseHelper(),
        .secrets = helper.GetSecretsHelper(),
        .claude = helper.GetService<Claude::ClaudeClient>(),
        .prices = *helper.GetService<Claude::PriceTable>(),
        .context = helper.GetService<AssistantContextProvider>(),
        .studioKey = StudioKey(helper),
    };
    // A test may register the services without InstallAssistant.
    if (const auto loading = helper.GetService<ToolLoading>()) parts.toolLoading = *loading;
    parts.makeTools = [catalogs = helper.GetService<AssistantCatalogs>(),
                          provider = helper.GetService<AssistantToolProvider>(),
                          live = std::make_shared<const LiveRequest>(helper.App(), req),
                          // Its services stay for as long as the turn does.
                          resources = helper.GetTenantResources()](Transaction& transaction,
                          const AssistantPerson& person, std::shared_ptr<PageState> page) {
        std::vector<AssistantTool> tools =
            MakePageTools(catalogs->For(person.permissions), std::move(page));
        for (AssistantTool& tool : provider->MakeTools(transaction, live, person)) {
            tools.push_back(std::move(tool));
        }
        return tools;
    };
    return parts;
}

crow::response ReplyAnswer(const TurnReply& reply) {
    switch (reply.outcome) {
    case TurnReply::Outcome::Limited: return AtLimit(reply.limit);
    case TurnReply::Outcome::NotFound: return ErrorResponse::NotFound("There is no such conversation.");
    case TurnReply::Outcome::CardAnswered:
        return Conflict("This was already answered.", "assistant_card_answered");
    case TurnReply::Outcome::CardExpired:
        return Conflict("This has expired. Ask again.", "assistant_card_expired");
    case TurnReply::Outcome::Answered: break;
    }
    Json::JsonObject json{
        {"conversation_id", reply.conversationId},
        {"new_conversation", reply.newConversation},
        {"conversation_over", reply.conversationOver},
        {"message_id", reply.messageId},
        {"text", reply.text},
        {"steps", Json::Value(reply.steps)},
        {"actions", Json::Value(reply.actions)},
        {"card", nullptr},
    };
    if (reply.card) {
        json["card"] = Json::Value(Json::JsonObject{{"action_id", reply.card->actionId},
            {"card", reply.card->card}, {"expires_us", reply.card->expiresUs}});
    }
    if (!reply.cardStatus.empty()) {
        json["answered_card"] = Json::Value(
            Json::JsonObject{{"status", reply.cardStatus}, {"message", reply.cardMessage}});
    }
    if (reply.messagesLeft) json["messages_left"] = *reply.messagesLeft;
    return JsonAnswer(std::move(json));
}

// Gives the turn to the assistant's threads. False, with `resp` set, when they
// are all busy and the queue is full.
bool HandOff(EndpointAuthHelper& helper, const crow::request& req, crow::response& resp,
    const AssistantPerson& person, std::function<TurnReply(TurnRunner&)> turn) {
    auto deferred = std::make_shared<DeferredResponse>(req, resp);
    // From now, not from when a thread is free: the browser is waiting already.
    const auto deadline = std::chrono::steady_clock::now() + kLongestTurn;
    auto run = [deferred, parts = MakeParts(helper, req), person, deadline, turn = std::move(turn)] {
        try {
            TurnRunner runner(parts, person, deadline);
            deferred->Finish(ReplyAnswer(turn(runner)));
        } catch (const std::exception& e) {
            deferred->Finish(ErrorResponse::InternalError(e.what()));
        } catch (...) {
            deferred->Finish(ErrorResponse::InternalError("assistant turn: unknown exception"));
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
        resp = ErrorResponse::InternalError("assistant: unknown exception");
    }
    resp.end();
}

class SetupRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/assistant/status")
            .methods(crow::HTTPMethod::Get)([=](const crow::request& req, crow::response& resp) {
                Handle(webApp, req, resp, [&](EndpointAuthHelper& helper) {
                    GetAssistantStatus(helper, resp);
                    return false;
                });
            });
        CROW_ROUTE(webApp->GetApp(), "/api/assistant/notice")
            .methods(crow::HTTPMethod::Post)([=](const crow::request& req, crow::response& resp) {
                Handle(webApp, req, resp, [&](EndpointAuthHelper& helper) {
                    PostAssistantNotice(helper, req, resp);
                    return false;
                });
            });
        CROW_ROUTE(webApp->GetApp(), "/api/assistant/routes")
            .methods(crow::HTTPMethod::Get)([=](const crow::request& req, crow::response& resp) {
                Handle(webApp, req, resp, [&](EndpointAuthHelper& helper) {
                    GetAssistantRoutes(helper, resp);
                    return false;
                });
            });
        CROW_ROUTE(webApp->GetApp(), "/api/assistant/conversations")
            .methods(crow::HTTPMethod::Post)([=](const crow::request& req, crow::response& resp) {
                Handle(webApp, req, resp, [&](EndpointAuthHelper& helper) {
                    PostAssistantConversation(helper, req, resp);
                    return false;
                });
            });
        CROW_ROUTE(webApp->GetApp(), "/api/assistant/conversations/<int>")
            .methods(crow::HTTPMethod::Get)(
                [=](const crow::request& req, crow::response& resp, int64_t id) {
                    Handle(webApp, req, resp, [&](EndpointAuthHelper& helper) {
                        GetAssistantConversation(helper, resp, id);
                        return false;
                    });
                });
        CROW_ROUTE(webApp->GetApp(), "/api/assistant/conversations/<int>/messages")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp, int64_t id) {
                    Handle(webApp, req, resp, [&](EndpointAuthHelper& helper) {
                        return PostAssistantMessage(helper, req, resp, id);
                    });
                });
        CROW_ROUTE(webApp->GetApp(), "/api/assistant/actions/<int>/confirm")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp, int64_t id) {
                    Handle(webApp, req, resp, [&](EndpointAuthHelper& helper) {
                        return PostAssistantCardAnswer(helper, req, resp, id, /*confirm=*/true);
                    });
                });
        CROW_ROUTE(webApp->GetApp(), "/api/assistant/actions/<int>/cancel")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp, int64_t id) {
                    Handle(webApp, req, resp, [&](EndpointAuthHelper& helper) {
                        return PostAssistantCardAnswer(helper, req, resp, id, /*confirm=*/false);
                    });
                });
        CROW_ROUTE(webApp->GetApp(), "/api/assistant/messages/<int>/feedback")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp, int64_t id) {
                    Handle(webApp, req, resp, [&](EndpointAuthHelper& helper) {
                        PostAssistantFeedback(helper, req, resp, id);
                        return false;
                    });
                });
    }
} g_setupRouting;

}  // namespace

void GetAssistantStatus(EndpointAuthHelper& helper, crow::response& resp) {
    helper.GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
        const std::optional<Caller> caller = Admit(transaction, helper, resp);
        if (!caller) {
            if (resp.code == 403) resp = JsonAnswer({{"available", false}});
            return;
        }
        const AssistantSettings& settings = caller->settings;
        const bool seen = TableHelpers::AssistantNoticeAcknowledgements(helper.GetDatabaseHelper())
            .HasAcknowledged(transaction, caller->person.id, NoticeVersion(caller->source));
        Json::JsonObject json{
            {"available", true},
            {"display_name", settings.displayName},
            {"retention_days", settings.retentionDays},
            {"share_flagged", settings.shareFlagged},
            {"notice", Json::Value(Json::JsonObject{
                {"needed", !seen},
                {"version", NoticeVersion(caller->source)},
                {"text", NoticeText(settings.displayName, caller->studioName, settings.retentionDays,
                    caller->source)},
            })},
            {"limit", nullptr},
        };
        const TurnDecision decision =
            AssistantLimits(helper.GetDatabaseHelper(), settings, caller->timeZone,
                helper.GetSecretsHelper())
                .Check(transaction, caller->person.tier, caller->person.id);
        if (decision.Allowed()) {
            json["messages_left"] = decision.messagesLeft + 1;  // the next one included
        } else {
            Json::JsonObject limit = LimitJson(decision);
            limit["message"] = decision.message;
            json["limit"] = Json::Value(std::move(limit));
        }
        resp = JsonAnswer(std::move(json));
    });
}

void PostAssistantNotice(EndpointAuthHelper& helper, const crow::request& req, crow::response& resp) {
    ForCaller(helper, resp, [&](Transaction& transaction, const Caller& caller) {
        const std::optional<Json::Value> body = ReadBody(req, resp);
        if (!body) return;
        const Json::Value* version = Member(*body, "version");
        if (version == nullptr || !version->Is<int64_t>()) {
            resp = ErrorResponse::ValidationError("Say which version of the notice was read.", "version");
            return;
        }
        // A page left open while the notice changed showed the old one.
        if (version->Get<int64_t>() != NoticeVersion(caller.source)) {
            resp = Conflict("The notice has changed. Read the new one.", "assistant_notice_changed");
            return;
        }
        TableHelpers::AssistantNoticeAcknowledgements(helper.GetDatabaseHelper())
            .Acknowledge(transaction, caller.person.id, NoticeVersion(caller.source));
        resp = JsonAnswer({{"version", NoticeVersion(caller.source)}});
    });
}

void PostAssistantConversation(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp) {
    ForCaller(helper, resp, [&](Transaction& transaction, const Caller& caller) {
        TurnRunner runner(MakeParts(helper, req), caller.person, {});
        resp = JsonAnswer({{"conversation_id", runner.StartConversation(transaction)}});
    });
}

void GetAssistantConversation(
    EndpointAuthHelper& helper, crow::response& resp, int64_t conversationId) {
    ForCaller(helper, resp, [&](Transaction& transaction, const Caller& caller) {
        const KeyValueTable conversation =
            OwnConversation(transaction, helper, caller, conversationId);
        if (conversation.empty()) {
            resp = ErrorResponse::NotFound("There is no such conversation.");
            return;
        }
        Json::JsonArray messages;
        for (const KeyValueTable& row :
             TableHelpers::AssistantMessages(helper.GetDatabaseHelper())
                 .GetMessages(transaction, conversationId)) {
            const std::string& text = Column(row, DbSchema::kAssistantMessagesDisplayText);
            if (text.empty()) continue;  // a notice, or only tools' results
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
        Json::JsonObject json{
            {"conversation_id", conversationId},
            {"open", Column(conversation, DbSchema::kAssistantConversationsStatus)
                == DbSchema::kAssistantConversationsStatusOpen},
            {"messages", Json::Value(std::move(messages))},
            {"card", nullptr},
        };
        const int64_t nowUs =
            std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT now_us()"));
        for (const KeyValueTable& action :
             TableHelpers::AssistantActions(helper.GetDatabaseHelper())
                 .GetPendingActions(transaction, conversationId)) {
            const int64_t expiresUs =
                std::stoll(Column(action, DbSchema::kAssistantActionsCreatedUs)) + kCardLifeUs;
            if (expiresUs <= nowUs) continue;
            json["card"] = Json::Value(Json::JsonObject{
                {"action_id", static_cast<int64_t>(
                    std::stoll(Column(action, DbSchema::kAssistantActionsId)))},
                {"card", Json::Value::FromText(Column(action, DbSchema::kAssistantActionsCardJson))},
                {"expires_us", expiresUs},
            });
        }
        resp = JsonAnswer(std::move(json));
    });
}

void GetAssistantRoutes(EndpointAuthHelper& helper, crow::response& resp) {
    ForCaller(helper, resp, [&](Transaction&, const Caller& caller) {
        resp = crow::response(200);
        resp.set_header("Content-Type", "application/json");
        resp.body = helper.GetService<AssistantCatalogs>()
            ->For(caller.person.permissions).ToJson().ToString();
    });
}

void PostAssistantFeedback(EndpointAuthHelper& helper, const crow::request& req,
    crow::response& resp, int64_t messageId) {
    ForCaller(helper, resp, [&](Transaction& transaction, const Caller& caller) {
        const std::optional<Json::Value> body = ReadBody(req, resp);
        if (!body) return;
        TableHelpers::AssistantMessages messages(helper.GetDatabaseHelper());
        const KeyValueTable message = messages.LookupMessage(transaction, messageId);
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
        messages.SetFeedback(transaction, messageId, thumb, note);
        resp = JsonAnswer({{"message_id", messageId}, {"feedback", *feedback}});
    });
}

bool PostAssistantMessage(EndpointAuthHelper& helper, const crow::request& req,
    crow::response& resp, int64_t conversationId) {
    std::optional<AssistantPerson> person;
    PageContext page;
    const std::string text = TypedText(req, "text");
    ForCaller(helper, resp, [&](Transaction& transaction, const Caller& caller) {
        if (!TableHelpers::AssistantNoticeAcknowledgements(helper.GetDatabaseHelper())
                 .HasAcknowledged(transaction, caller.person.id, NoticeVersion(caller.source))) {
            resp = Conflict("Read the notice and press Got it first.", "assistant_notice_required");
            return;
        }
        const std::optional<Json::Value> body = ReadBody(req, resp);
        if (!body) return;
        if (IsBlank(text) || CharacterCount(text) > kLongestMessage) {
            resp = ErrorResponse::ValidationError("Write a message of 1 to 2,000 characters.", "text");
            return;
        }
        if (OwnConversation(transaction, helper, caller, conversationId).empty()) {
            resp = ErrorResponse::NotFound("There is no such conversation.");
            return;
        }
        // The turn decides, and counts, once a thread has it. This one spares
        // the queue, and a message that finds it full costs nothing.
        const TurnDecision decision =
            AssistantLimits(helper.GetDatabaseHelper(), caller.settings, caller.timeZone,
                helper.GetSecretsHelper())
                .CheckMessage(transaction, caller.person.tier, caller.person.id);
        if (!decision.Allowed()) {
            resp = AtLimit(decision);
            return;
        }
        if (const Json::Value* pageJson = Member(*body, "page")) {
            page = ReadPageContext(*pageJson,
                helper.GetService<AssistantCatalogs>()->For(caller.person.permissions));
        }
        person = caller.person;
    });
    return person && HandOff(helper, req, resp, *person, [=](TurnRunner& runner) {
        return runner.AnswerMessage(conversationId, text, page);
    });
}

bool PostAssistantCardAnswer(EndpointAuthHelper& helper, const crow::request& req,
    crow::response& resp, int64_t actionId, bool confirm) {
    std::optional<AssistantPerson> person;
    PageContext page;
    ForCaller(helper, resp, [&](Transaction& transaction, const Caller& caller) {
        const std::optional<Json::Value> body = ReadBody(req, resp);
        if (!body) return;
        const KeyValueTable action = TableHelpers::AssistantActions(helper.GetDatabaseHelper())
            .GetAction(transaction, actionId);
        if (action.empty()
            || Column(action, DbSchema::kAssistantActionsPersonId) != StringFromInt(caller.person.id)) {
            resp = ErrorResponse::NotFound("There is no such card.");
            return;
        }
        if (const Json::Value* pageJson = Member(*body, "page")) {
            page = ReadPageContext(*pageJson,
                helper.GetService<AssistantCatalogs>()->For(caller.person.permissions));
        }
        person = caller.person;
    });
    return person && HandOff(helper, req, resp, *person, [=](TurnRunner& runner) {
        return runner.AnswerCard(actionId, confirm, page);
    });
}

}  // namespace Endpoints
