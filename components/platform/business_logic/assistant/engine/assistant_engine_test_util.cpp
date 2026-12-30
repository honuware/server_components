#include "business_logic/assistant/engine/assistant_engine_test_util.h"

#include <stdexcept>
#include <utility>

namespace Assistant::Test {

namespace {

AssistantTool MakeTool(
    const std::string& name, ToolKind kind, const std::string& label, AssistantTool::Function run) {
    AssistantTool tool;
    tool.name = name;
    tool.kind = kind;
    tool.description = "For tests.";
    tool.stepLabel = label;
    tool.schema = ObjectSchema({{"text", StringSchema("Any text")}});
    tool.run = std::move(run);
    return tool;
}

Json::Value Object(const std::string& key, const std::string& value) {
    return Json::Value(Json::JsonObject{{key, value}});
}

}  // namespace

AssistantCatalogs MakeCatalogs() {
    AssistantCatalogs catalogs;
    CatalogRoute home;
    home.name = "home";
    home.title = "Home";
    home.path = "/";
    CatalogRoute booking;
    booking.name = "booking";
    booking.title = "Your booking";
    booking.path = "/bookings/:id";
    booking.parameters = {
        {{"id", ValueType::Id, {}}, CatalogParameter::Place::Path, true,
            "which booking", "things_find"},
        {{"day", ValueType::Date, {}}, CatalogParameter::Place::Query, false},
        {{"forPersonId", ValueType::Id, {}}, CatalogParameter::Place::State, false},
    };
    booking.anchors = {{"cancel-button", "Cancel booking"}};
    CatalogRoute reports;
    reports.name = "reports";
    reports.title = "Reports";
    reports.path = "/reports";
    reports.anchors = {{"export-button", "Export"}};
    reports.permissions = {"view_reports"};
    catalogs.routes = {home, booking, reports};
    catalogs.forms = {
        {"booking_note", "booking",
            {{"note", ValueType::Text, {}}, {"size", ValueType::Choice, {"small", "large"}}}, {}},
        {"report_filter", "reports", {{"from", ValueType::Date, {}}}, {}},
    };
    return catalogs;
}

std::vector<AssistantTool> MakeSiteTools(std::shared_ptr<ToolLog> log) {
    const auto text = [](const Json::Value& input) { return input["text"].Get<std::string>(); };
    AssistantTool find = MakeTool("things_find", ToolKind::Read, "Looked up things",
        [=](const Json::Value& input) {
            log->calls.push_back("things_find " + text(input));
            if (text(input) == "boom") throw std::runtime_error("the database said no");
            return ToolOutcome::Result(Object("found", text(input)));
        });
    AssistantTool cart = MakeTool("cart_add", ToolKind::Cart, "Added it to your cart",
        [=](const Json::Value& input) {
            log->calls.push_back("cart_add " + text(input));
            return ToolOutcome::BrowserAction(Json::Value(Json::JsonObject{
                {"type", "add_to_cart"}, {"line", text(input)}}), Object("in_cart", text(input)));
        });
    AssistantTool change = MakeTool("thing_change", ToolKind::Confirm, "Changed it",
        [=](const Json::Value& input) {
            log->calls.push_back("thing_change " + text(input));
            return text(input) == "refuse" ? ToolOutcome::Refused("closed", "It closed.")
                                           : ToolOutcome::Result(Object("changed", text(input)));
        });
    change.permissions = {"change_things"};
    change.buildCard = [=](const Json::Value& input) {
        log->calls.push_back("card " + text(input));
        return text(input) == "nothing" ? ToolOutcome::Result(Object("already", "so"))
                                        : ToolOutcome::PendingConfirm(Object("title", "Change " + text(input)));
    };
    AssistantTool staff = MakeTool("staff_find", ToolKind::Read, "Looked up staff",
        [=](const Json::Value& input) { return ToolOutcome::Result(Object("staff", text(input))); });
    staff.permissions = {"staff_access"};
    return {find, cart, change, staff};
}

void OpenTransactions::RunInTransaction(DatabaseFunc databaseFunc) {
    ++open_;
    try {
        inner_->RunInTransaction(std::move(databaseFunc));
    } catch (...) {
        --open_;
        throw;
    }
    --open_;
}

std::string ResponseJson(
    const std::string& contentJson, const std::string& stopReason, int64_t inputTokens) {
    return R"({"id":"msg_1","type":"message","role":"assistant","model":"m","content":)" + contentJson
        + R"(,"stop_reason":")" + stopReason + R"(","usage":{"input_tokens":)"
        + std::to_string(inputTokens) + R"(,"output_tokens":10}})";
}

std::string ToolUse(const std::string& id, const std::string& name, const std::string& inputJson) {
    return R"({"type":"tool_use","id":")" + id + R"(","name":")" + name + R"(","input":)" + inputJson + "}";
}

}  // namespace Assistant::Test
