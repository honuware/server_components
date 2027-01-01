#include "business_logic/assistant/engine/assistant_context.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "db_schema/permissions.h"
#include "db_schema/roles.h"
#include "endpoints/endpoint_test_helper.h"
#include "sql_util/table_helpers/people.h"
#include "sql_util/table_helpers/role_assignments.h"
#include "sql_util/table_helpers/roles.h"

namespace Assistant {
namespace {

using ::testing::Contains;

TEST(AssistantContextTest, TheTierComesFromTheRoleAndThePermissions) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AssistantTiers", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        const std::vector<std::string> staffPermissions = {"teach", "sell"};
        const auto load = [&](int64_t id) {
            return LoadAssistantPerson(transaction, id, staffPermissions);
        };
        const int64_t id = helper.SignInAsNewPerson(transaction, "tiers@example.com");
        ASSERT_TRUE(load(id));
        EXPECT_EQ(load(id)->tier, Tier::Member);
        EXPECT_FALSE(load(id)->firstName.empty());

        helper.GrantPermissionToPerson(transaction, id, "rent_rooms");
        EXPECT_EQ(load(id)->tier, Tier::Member);
        EXPECT_THAT(load(id)->permissions, Contains("rent_rooms"));
        helper.GrantPermissionToPerson(transaction, id, "sell");
        EXPECT_EQ(load(id)->tier, Tier::Staff);

        const KeyValueTable admin = TableHelpers::Roles(testDb.GetDatabaseHelper())
            .GetRole(transaction, DbSchema::kRoleNameAdmin);
        transaction.RunSqlStatement(
            "INSERT INTO role_assignments (person_id, role_id) VALUES ($1, $2)",
            StringFromInt(id), admin.at("id"));
        EXPECT_EQ(load(id)->tier, Tier::Admin);
    });
}

TEST(AssistantContextTest, ItIsNotForTheSchedulerOrAPasswordThatMustChange) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AssistantExcluded", [&](Transaction& transaction) {
        EndpointTestHelper helper(transaction, testDb);
        const int64_t scheduler = helper.SignInAsNewPerson(transaction, "jobs@example.com");
        helper.GrantPermissionToPerson(transaction, scheduler, DbSchema::kPermissionRunScheduledJobs);
        EXPECT_FALSE(LoadAssistantPerson(transaction, scheduler, {}));

        const int64_t person = helper.SignInAsNewPerson(transaction, "change@example.com");
        TableHelpers::People(testDb.GetDatabaseHelper())
            .SetMustChangePassword(transaction, person, true);
        EXPECT_FALSE(LoadAssistantPerson(transaction, person, {}));
        EXPECT_FALSE(LoadAssistantPerson(transaction, 999999999, {}));
    });
}

// An application that gives its instructions in one part.
class OnePartContext : public AssistantContextProvider {
public:
    std::vector<std::string> StaffPermissions() const override { return {}; }
    std::string StudioName(const Studio&) override { return "Test Studio"; }
    std::string StudioTimeZone(const Studio&) override { return "America/Los_Angeles"; }
    std::string KnowledgeText(const Studio&, const AssistantPerson&) override { return "Everything."; }
    std::string PersonFacts(const Studio&, const AssistantPerson&) override { return ""; }
};

TEST(AssistantContextTest, NothingIsSharedUnlessTheApplicationSaysSo) {
    OnePartContext context;
    for (const Tier tier : {Tier::Visitor, Tier::Member, Tier::Staff, Tier::Admin}) {
        EXPECT_EQ(context.SharedText(tier, {"sell"}), "");
    }
}

TEST(AssistantContextTest, ItIsNotForThePlatformsSupport) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AssistantSupport", [&](Transaction& transaction) {
        const int64_t support =
            TableHelpers::People(testDb.GetDatabaseHelper()).EnsureSupportPerson(transaction);
        EXPECT_FALSE(LoadAssistantPerson(transaction, support, {}));
    });
}

}  // namespace
}  // namespace Assistant
