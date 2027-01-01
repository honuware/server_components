#include "endpoints/platform_request_tool.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "business_logic/assistant/engine/assistant_prompt.h"
#include "business_logic/assistant/engine/assistant_text.h"
#include "db_schema/assistant_tables.h"
#include "db_schema/people.h"
#include "db_schema/platform_requests.h"
#include "endpoints/endpoint_auth_helper.h"
#include "endpoints/platform_requests.h"
#include "sql_util/table_helpers/assistant_messages.h"
#include "sql_util/table_helpers/assistant_reads.h"
#include "sql_util/table_helpers/people.h"
#include "util/claude/raw_json.h"
#include "util/logging.h"
#include "util/types.h"

namespace Endpoints {

namespace {

using namespace Assistant;

constexpr std::string_view kShowChoices = "page_show_choices";

// What the route takes.
constexpr size_t kLongestWords = 4000;  // characters

constexpr std::string_view kDoesTheSiteDoThis =
    R"(When they ask whether this website can do something, or ask for something it should do
- Look first in your guides, the site map and your own tools.
- If the website does it, give the steps with the exact button labels from the guide, and offer to open the page.
- If it doesn't, or you can't tell, say so plainly and call platform_send_request, which offers them Send to the platform team: the people who build this website. It is a question when they want to know how, and a feature request when they want something added.
- Never make up steps, and never say the website can do something unless a guide or a tool of yours shows it.)";

constexpr const char* kNotSent = "It wasn't sent, and nothing left the studio. Try again in a few minutes.";

const std::string& Column(const KeyValueTable& row, std::string_view name) {
    return row.at(std::string(name));
}

bool WorksHere(const AssistantPerson& person) {
    return person.tier == Tier::Staff || person.tier == Tier::Admin;
}

// The buttons a reply offered with page_show_choices.
void AddOfferedChoices(const KeyValueTable& reply, std::set<std::string>& offered) {
    const auto blocks = Claude::RawElements(Column(reply, DbSchema::kAssistantMessagesContentJson));
    if (!blocks) return;
    for (std::string_view block : *blocks) {
        const auto name = Claude::RawMember(block, "name");
        const auto input = Claude::RawMember(block, "input");
        if (!name || !input || Claude::StringFromJson(*name) != kShowChoices) continue;
        const auto choices = Claude::RawMember(*input, "choices");
        const auto labels = choices ? Claude::RawElements(*choices) : std::nullopt;
        if (!labels) continue;
        for (std::string_view label : *labels) {
            if (const auto text = Claude::StringFromJson(label)) offered.insert(StringTrim(*text));
        }
    }
}

// The name, in the site map, of the page the person is on. Never the title the
// browser gives, which can name whoever the page is about.
std::string PageName(const crow::request& request, const AssistantCatalogs& mine) {
    const auto page = Claude::IsJson(request.body)
        ? Claude::RawMember(request.body, "page") : std::nullopt;
    if (!page) return "";
    const CatalogRoute* route =
        mine.FindRoute(ReadPageContext(Json::Value::FromText(std::string(*page)), mine).route);
    return route != nullptr ? route->title : "";
}

std::string CardText(const std::string& kind, const std::string& words, const std::string& page,
    const std::string& sender) {
    return "This goes to the people who build this website. They answer by email.\n\nKind: "
        + std::string(kind == DbSchema::kPlatformRequestsKindQuestion ? "Question" : "Feature request")
        + (page.empty() ? "" : "\nPage: " + page) + "\nYour words:\n" + words + "\n\nFrom: " + sender
        + ", with the studio's name\n\nNothing else is sent.";
}

ToolOutcome BuildCard(const LiveRequestPtr& live, const AssistantPerson& person,
    const AssistantCatalogs& mine, const Json::Value& input) {
    std::vector<int64_t> countingBack;
    for (const Json::Value& number : input["messages"].GetArray()) {
        countingBack.push_back(number.Get<int64_t>());
    }
    if (countingBack.empty()
        || std::any_of(countingBack.begin(), countingBack.end(), [](int64_t n) { return n < 1; })) {
        return ToolOutcome::Refused("bad_input", "Name at least one message, 1 being their latest.");
    }

    crow::response unused;
    EndpointAuthHelper helper(live->App(), live->Request(), unused);
    helper.Initialize();
    std::string words;
    std::string sender;
    helper.GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
        const TableHelpers::AssistantReads reads;
        const int64_t conversation = reads.GetAnsweringConversation(transaction, person.id);
        words = TypedWords(TableHelpers::AssistantMessages(helper.GetDatabaseHelper())
                               .GetMessages(transaction, conversation),
            reads.GetEarlierRepliesCalling(transaction, conversation, kShowChoices), countingBack);
        const KeyValueTable row =
            TableHelpers::People(helper.GetDatabaseHelper()).GetPersonById(transaction, person.id);
        sender = Column(row, DbSchema::kPeopleFirstName) + " " + Column(row, DbSchema::kPeopleLastName)
            + " (" + std::string(TierName(person.tier)) + "), " + Column(row, DbSchema::kPeopleEmail);
    });
    if (IsBlank(words)) {
        return ToolOutcome::Refused("nothing_typed",
            "Only words the person typed can be sent, and those messages have none. Ask them to "
            "write what they'd like to send.");
    }
    if (CharacterCount(words) > kLongestWords) {
        return ToolOutcome::Refused(
            "too_long", "That's more than 4,000 characters. Choose fewer of their messages.");
    }
    const std::string kind = input["kind"].Get<std::string>();
    const std::string page = PageName(live->Request(), mine);
    return ToolOutcome::PendingConfirm(Json::Value(Json::JsonObject{
        {"title", "Send to the platform team"},
        {"class", "notifies"},
        {"text", CardText(kind, words, page, sender)},
        {"request", Json::Value(Json::JsonObject{{"kind", kind}, {"words", words}, {"page", page}})},
    }));
}

// Sends what the card the person just confirmed says, as them.
ToolOutcome Send(const LiveRequestPtr& live, const AssistantPerson& person) {
    crow::response answer;
    EndpointAuthHelper helper(live->App(), live->Request(), answer);
    helper.Initialize();
    std::string body;
    helper.GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
        const TableHelpers::AssistantReads reads;
        const KeyValueTable action = reads.GetConfirmedAction(transaction,
            reads.GetAnsweringConversation(transaction, person.id), kPlatformRequestToolName);
        if (action.empty()) return;
        const auto request =
            Claude::RawMember(Column(action, DbSchema::kAssistantActionsCardJson), "request");
        if (request) body = std::string(*request);
    });
    if (body.empty()) {
        LogError() << "[platform_requests] event=no_confirmed_card person=" << person.id << "\n";
        return ToolOutcome::Refused("not_sent", kNotSent);
    }
    crow::request request = live->Request();
    request.body = std::move(body);
    PostAssistantPlatformRequest(helper, request, answer);
    if (answer.code != 200) return ToolOutcome::Refused("not_sent", kNotSent);
    return ToolOutcome::Result(Json::Value(Json::JsonObject{
        {"sent", true}, {"message", "The platform team has it, and will answer the person by email."}}));
}

AssistantTool MakeSendTool(
    LiveRequestPtr live, const AssistantPerson& person, std::shared_ptr<AssistantCatalogs> catalogs) {
    AssistantTool tool;
    tool.name = kPlatformRequestToolName;
    tool.kind = ToolKind::Confirm;
    tool.stepLabel = "Sent it to the platform team";
    tool.description =
        "(confirm) Sends the person's own words to the people who build this website: a question you "
        "couldn't answer from your guides and tools, or something they'd like the website to do. You "
        "choose which of their messages to send; you can't add words to them.";
    tool.schema = ObjectSchema({
        {"kind", EnumSchema("What it is", {std::string(DbSchema::kPlatformRequestsKindQuestion),
            std::string(DbSchema::kPlatformRequestsKindFeatureRequest)})},
        {"messages", ArraySchema(
            "Which of the person's messages say it, counting back: 1 is their latest, 2 the one "
            "before it. Only the ones that are about it.",
            Json::Value(Json::JsonObject{{"type", "integer"}}))},
    });
    tool.buildCard = [live, person, catalogs](const Json::Value& input) {
        return BuildCard(live, person, catalogs->For(person.permissions), input);
    };
    tool.run = [live, person](const Json::Value&) { return Send(live, person); };
    return tool;
}

class ToolsWithPlatformRequests : public AssistantToolProvider {
public:
    ToolsWithPlatformRequests(
        std::shared_ptr<AssistantToolProvider> inner, std::shared_ptr<AssistantCatalogs> catalogs)
        : inner_(std::move(inner)), catalogs_(std::move(catalogs)) {}

    std::vector<AssistantTool> MakeTools(Transaction& transaction, const LiveRequestPtr& live,
        const AssistantPerson& person) override {
        std::vector<AssistantTool> tools = inner_->MakeTools(transaction, live, person);
        // By tier, as an admin's role need not hold any staff permission.
        if (WorksHere(person)) tools.push_back(MakeSendTool(live, person, catalogs_));
        return tools;
    }

private:
    std::shared_ptr<AssistantToolProvider> inner_;
    std::shared_ptr<AssistantCatalogs> catalogs_;
};

class ContextWithPlatformRequests : public AssistantContextProvider {
public:
    explicit ContextWithPlatformRequests(AssistantContextProviderPtr inner) : inner_(std::move(inner)) {}

    std::vector<std::string> StaffPermissions() const override { return inner_->StaffPermissions(); }
    std::string StudioName(const Studio& studio) override { return inner_->StudioName(studio); }
    std::string StudioTimeZone(const Studio& studio) override { return inner_->StudioTimeZone(studio); }
    std::string KnowledgeText(const Studio& studio, const AssistantPerson& person) override {
        const std::string knowledge = inner_->KnowledgeText(studio, person);
        if (!WorksHere(person)) return knowledge;
        return std::string(kDoesTheSiteDoThis) + (knowledge.empty() ? "" : "\n\n" + knowledge);
    }
    std::string SharedText(Assistant::Tier tier, const std::set<std::string>& permissions) override {
        return inner_->SharedText(tier, permissions);
    }
    std::string PersonFacts(const Studio& studio, const AssistantPerson& person) override {
        return inner_->PersonFacts(studio, person);
    }

private:
    AssistantContextProviderPtr inner_;
};

}  // namespace

AssistantParts WithPlatformRequests(AssistantParts parts) {
    // InstallAssistant says what's missing.
    if (!parts.tools || !parts.catalogs || !parts.context) return parts;
    parts.tools = std::make_shared<ToolsWithPlatformRequests>(std::move(parts.tools), parts.catalogs);
    parts.context = std::make_shared<ContextWithPlatformRequests>(std::move(parts.context));
    return parts;
}

std::string TypedWords(const KeyValueTableArray& rows, const KeyValueTableArray& earlierReplies,
    const std::vector<int64_t>& countingBack) {
    struct Said {
        std::string text;
        bool typed;
    };
    std::vector<Said> said;
    std::set<std::string> offered;
    for (const KeyValueTable& reply : earlierReplies) AddOfferedChoices(reply, offered);
    for (const KeyValueTable& row : rows) {
        const std::string& role = Column(row, DbSchema::kAssistantMessagesRole);
        if (role == DbSchema::kAssistantMessagesRoleAssistant) {
            AddOfferedChoices(row, offered);
        } else if (role == DbSchema::kAssistantMessagesRoleUser) {
            // What they sent. Tools' results are stored as a user message too,
            // with nothing here.
            const std::string& text = Column(row, DbSchema::kAssistantMessagesDisplayText);
            if (!text.empty()) said.push_back({text, offered.count(StringTrim(text)) == 0});
        }
    }
    std::string words;
    for (size_t i = 0; i < said.size(); ++i) {
        const int64_t back = static_cast<int64_t>(said.size() - i);
        if (!said[i].typed
            || std::find(countingBack.begin(), countingBack.end(), back) == countingBack.end()) {
            continue;
        }
        words += (words.empty() ? "" : "\n\n") + said[i].text;
    }
    return words;
}

}  // namespace Endpoints
