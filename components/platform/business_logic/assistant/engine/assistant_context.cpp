#include "business_logic/assistant/engine/assistant_context.h"

#include <algorithm>

#include "db_schema/people.h"
#include "db_schema/permissions.h"
#include "db_schema/roles.h"
#include "sql_util/table_helpers/people.h"

namespace Assistant {

namespace {

// One query, rather than one per role and permission.
constexpr std::string_view kSqlPerson =
    "SELECT first_name, email, must_change_password, "
    "EXISTS (SELECT 1 FROM role_assignments ra JOIN roles r ON r.id = ra.role_id "
    "        WHERE ra.person_id = people.id AND r.name = $2) AS is_admin "
    "FROM people WHERE id = $1";

constexpr std::string_view kSqlPermissions =
    "SELECT DISTINCT p.name FROM role_assignments ra "
    "JOIN role_permissions rp ON rp.role_id = ra.role_id "
    "JOIN permissions p ON p.id = rp.permission_id WHERE ra.person_id = $1";

}  // namespace

std::optional<AssistantPerson> LoadAssistantPerson(
    Transaction& transaction, int64_t personId,
    const std::vector<std::string>& staffPermissions) {
    const KeyValueTableArray rows = transaction.RunSqlStatementReturningKeyValueTableArray(
        kSqlPerson, StringFromInt(personId), DbSchema::kRoleNameAdmin);
    if (rows.empty()) return std::nullopt;
    const KeyValueTable& row = rows.front();
    if (row.at(std::string(DbSchema::kPeopleMustChangePassword)) == "t") return std::nullopt;

    // Support looks at a client's site; it doesn't ask that site's helpdesk, whose
    // tools would do for an administrator what support may not.
    if (TableHelpers::IsSupportPersonEmail(row.at(std::string(DbSchema::kPeopleEmail)))) {
        return std::nullopt;
    }

    AssistantPerson person;
    person.id = personId;
    person.firstName = row.at(std::string(DbSchema::kPeopleFirstName));
    for (const KeyValueTable& permission : transaction.RunSqlStatementReturningKeyValueTableArray(
             kSqlPermissions, StringFromInt(personId))) {
        person.permissions.insert(permission.at("name"));
    }
    if (row.at("is_admin") == "t") {
        person.tier = Tier::Admin;
        return person;
    }
    if (person.permissions.count(std::string(DbSchema::kPermissionRunScheduledJobs)) > 0) {
        return std::nullopt;
    }
    const bool staff = std::any_of(staffPermissions.begin(), staffPermissions.end(),
        [&](const std::string& permission) { return person.permissions.count(permission) > 0; });
    person.tier = staff ? Tier::Staff : Tier::Member;
    return person;
}

}  // namespace Assistant
