#include "support_rules.h"

#include <algorithm>
#include <array>
#include <string>
#include <utility>

#include "db_schema/admin_table_permissions.h"
#include "db_schema/auth_events.h"
#include "db_schema/config_secrets.h"
#include "db_schema/device_tokens.h"
#include "db_schema/email_verifications.h"
#include "db_schema/external_login_codes.h"
#include "db_schema/login_attempts.h"
#include "db_schema/password_reset_tokens.h"
#include "db_schema/people.h"
#include "db_schema/permission_implications.h"
#include "db_schema/permissions.h"
#include "db_schema/person_external_logins.h"
#include "db_schema/role_assignments.h"
#include "db_schema/role_permissions.h"
#include "db_schema/roles.h"
#include "db_schema/sessions.h"
#include "sql_util/table_helpers/people.h"

namespace Console {
namespace {

// Who may do what, how people sign in, the site's settings, and the record.
constexpr std::array kTablesSupportNeverWrites = {
    DbSchema::kRolesTable, DbSchema::kRoleAssignmentsTable, DbSchema::kPermissionsTable,
    DbSchema::kRolePermissionsTable, DbSchema::kPermissionImplicationsTable,
    DbSchema::kAdminTablePermissionsTable, DbSchema::kSessionsTable,
    DbSchema::kDeviceTokensTable, DbSchema::kPasswordResetTokensTable,
    DbSchema::kEmailVerificationsTable, DbSchema::kPersonExternalLoginsTable,
    DbSchema::kExternalLoginCodesTable, DbSchema::kLoginAttemptsTable,
    DbSchema::kConfigSecretsTable, DbSchema::kAuthEventsTable,
};

class PaymentKeyGuard : public Secrets::SecretsHelper {
public:
    PaymentKeyGuard(Secrets::SecretsHelperPtr inner, DatabaseHelper databaseHelper,
        int64_t personId)
        : inner_(std::move(inner)), databaseHelper_(std::move(databaseHelper)),
          personId_(personId) {}

    std::string LookupSecret(Transaction& transaction, std::string_view name) const override {
        return inner_->LookupSecret(transaction, name);
    }
    KeyValueTable LookupSecrets(Transaction& transaction,
        const std::vector<std::string_view>& names) const override {
        return inner_->LookupSecrets(transaction, names);
    }
    KeyValueTable LookupStoredSecrets(Transaction& transaction,
        const std::vector<std::string_view>& names) const override {
        return inner_->LookupStoredSecrets(transaction, names);
    }
    void AddSecret(
        Transaction& transaction, std::string_view name, std::string_view value) override {
        if (IsPaymentKeySetting(name) &&
            TableHelpers::People(databaseHelper_).IsSupportPerson(transaction, personId_)) {
            throw SupportCannotChange();
        }
        inner_->AddSecret(transaction, name, value);
    }

private:
    Secrets::SecretsHelperPtr inner_;
    DatabaseHelper databaseHelper_;
    int64_t personId_;
};

}  // namespace

bool SupportMayWrite(
    std::string_view tableName, bool isUpdate, const Json::Value* rowValues) {
    if (tableName == DbSchema::kPeopleTable) {
        if (!isUpdate || rowValues == nullptr || !rowValues->HasChildren()) return false;
        const auto& columns = rowValues->GetChildren();
        return std::all_of(columns.begin(), columns.end(), [](const auto& column) {
            return column.first == DbSchema::kPeopleFirstName ||
                column.first == DbSchema::kPeopleLastName;
        });
    }
    return std::find(kTablesSupportNeverWrites.begin(), kTablesSupportNeverWrites.end(),
        tableName) == kTablesSupportNeverWrites.end();
}

bool IsPaymentKeySetting(std::string_view name) {
    if (name == "payment_processor" || name == "payment_mode") return true;
    if (name.starts_with("payment_")) name.remove_prefix(std::string_view("payment_").size());
    for (std::string_view processor : {"square", "stripe", "paypal", "authorize_net"}) {
        if (name.starts_with(processor)) return true;
    }
    return false;
}

Secrets::SecretsHelperPtr GuardPaymentKeys(
    Secrets::SecretsHelperPtr inner, DatabaseHelper databaseHelper, int64_t personId) {
    if (!inner) return inner;
    return std::make_shared<PaymentKeyGuard>(
        std::move(inner), std::move(databaseHelper), personId);
}

}  // namespace Console
