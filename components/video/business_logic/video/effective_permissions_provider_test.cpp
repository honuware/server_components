#include "business_logic/video/effective_permissions_provider.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "sql_util/table_helpers/role_assignments.h"
#include "sql_util/table_helpers/role_permissions.h"
#include "sql_util/table_helpers/roles.h"
#include "sql_util/table_helpers/video_table_test_support.h"
#include "test/src/util/database_test_helper.h"

namespace Video {
namespace {

TEST(EffectivePermissionsProviderTest, TheDefaultIsThePermissionsOfThePersonsRoles) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RolePermissionsProvider", [&](Transaction& transaction) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        TableHelpers::Roles roles(db);
        TableHelpers::RolePermissions rolePermissions(db);
        TableHelpers::RoleAssignments assignments(db);
        const int64_t person = VideoTest::AddPerson(transaction, testDb, "provider@example.com");
        const int64_t other = VideoTest::AddPerson(transaction, testDb, "provider-other@example.com");
        const int64_t gold = VideoTest::AddPermission(transaction, testDb, "provider_gold");
        const int64_t silver = VideoTest::AddPermission(transaction, testDb, "provider_silver");
        const int64_t bronze = VideoTest::AddPermission(transaction, testDb, "provider_bronze");
        const int64_t first = roles.AddRole(transaction, "provider_first", "");
        const int64_t second = roles.AddRole(transaction, "provider_second", "");
        const int64_t unheld = roles.AddRole(transaction, "provider_unheld", "");
        rolePermissions.AddRolePermission(transaction, first, gold);
        rolePermissions.AddRolePermission(transaction, second, gold);
        rolePermissions.AddRolePermission(transaction, second, silver);
        rolePermissions.AddRolePermission(transaction, unheld, bronze);
        assignments.AddRoleAssignment(transaction, person, first);
        assignments.AddRoleAssignment(transaction, person, second);

        const RolePermissionsProvider provider;
        EXPECT_THAT(provider.GetEffectivePermissionIds(transaction, db, person),
            ::testing::UnorderedElementsAre(gold, silver));
        EXPECT_THAT(provider.GetEffectivePermissionIds(transaction, db, other),
            ::testing::IsEmpty());
    });
}

}  // namespace
}  // namespace Video
