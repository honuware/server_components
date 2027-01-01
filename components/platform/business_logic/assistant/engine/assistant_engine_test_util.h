#pragma once

#include <memory>
#include <set>
#include <string>
#include <vector>

#include "business_logic/assistant/engine/assistant_catalogs.h"
#include "business_logic/assistant/engine/assistant_context.h"
#include "business_logic/assistant/engine/assistant_tool.h"
#include "sql_util/database_access/transaction_provider.h"
#include "util/claude/claude_client.h"

// A small made-up site for the assistant's tests: its pages, its tools and what
// it knows. Plain helpers each test calls, not a fixture.
namespace Assistant::Test {

// home, booking (/bookings/:id, with a form and an anchor), and reports, which
// needs view_reports.
AssistantCatalogs MakeCatalogs();

class SiteContext : public AssistantContextProvider {
public:
    std::vector<std::string> StaffPermissions() const override { return {"staff_access"}; }
    std::string StudioName(const Studio&) override { return "Test Studio"; }
    std::string StudioTimeZone(const Studio&) override { return "America/Los_Angeles"; }
    std::string KnowledgeText(const Studio&, const AssistantPerson&) override { return knowledge; }
    std::string SharedText(Tier tier, const std::set<std::string>& permissions) override {
        sharedPermissions = permissions;
        return shared.empty() ? "" : shared + std::string(TierName(tier));
    }
    std::string PersonFacts(const Studio&, const AssistantPerson&) override { return "Has a pass."; }

    std::string shared;  // with the tier's name after it
    std::set<std::string> sharedPermissions;  // whose it was last asked for
    std::string knowledge = "The studio opens at 9.";
};

// What the site's tools were asked to do, in order: "things_find mat".
struct ToolLog {
    std::vector<std::string> calls;
};

//   things_find {"text"}: a read. "boom" makes it throw.
//   cart_add {"text"}: a cart action.
//   thing_change {"text"}: a confirm tool. "nothing" has nothing to confirm, and
//     "refuse" is refused once confirmed.
//   staff_find {"text"}: a read that needs staff_access.
std::vector<AssistantTool> MakeSiteTools(std::shared_ptr<ToolLog> log);

// Knows how many of its transactions are open.
class OpenTransactions : public TransactionProvider {
public:
    explicit OpenTransactions(TransactionProviderPtr inner) : inner_(std::move(inner)) {}
    void RunInTransaction(DatabaseFunc databaseFunc) override;
    int Open() const { return open_; }

private:
    TransactionProviderPtr inner_;
    int open_ = 0;
};

// One Messages API response, as JSON.
std::string ResponseJson(
    const std::string& contentJson, const std::string& stopReason, int64_t inputTokens = 100);
// A tool_use block, as JSON.
std::string ToolUse(const std::string& id, const std::string& name, const std::string& inputJson);

}  // namespace Assistant::Test
