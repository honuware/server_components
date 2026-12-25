#include "password_rules_test_util.h"

#include <memory>
#include <utility>

#include <gtest/gtest.h>

#include "business_logic/tenancy/tenant_resolver.h"
#include "business_logic/tenancy/tenant_resources.h"
#include "endpoints/endpoint_test_helper.h"
#include "endpoints/web_app.h"
#include "sql_util/database_access/transaction_provider.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"

namespace Endpoints::Test {

namespace {

// Counts the transactions that are open.
class CountingTransactionProvider : public TransactionProvider {
public:
    CountingTransactionProvider(TransactionProviderPtr inner, std::shared_ptr<int> open)
        : inner_(std::move(inner)), open_(std::move(open)) {}

    void RunInTransaction(DatabaseFunc databaseFunc) override {
        struct Counted {
            explicit Counted(int& count) : count(count) { ++count; }
            ~Counted() { --count; }
            int& count;
        } counted(*open_);
        inner_->RunInTransaction(std::move(databaseFunc));
    }

private:
    TransactionProviderPtr inner_;
    std::shared_ptr<int> open_;
};

}  // namespace

Auth::Test::StandInLeakedPasswordCheckerPtr UseRealPasswordRules(
    EndpointTestHelper& endpointHelper) {
    endpointHelper.GetSecretsHelper()->AddSecretTest(Secrets::kAuthPasswordMinLength, "15");
    endpointHelper.GetSecretsHelper()->AddSecretTest(Secrets::kAuthPasswordCheckLeaked, "true");

    WebApp& webApp = endpointHelper.GetWebApp();
    auto open = std::make_shared<int>(0);
    Tenancy::TenantResourcesPtr resources = webApp.GetTenantResourceRegistry()->GetOrCreate(
        webApp.GetTenantResolver()->Resolve(EndpointTestHelper::kDefaultTestSiteKey).value());
    resources->transactionProvider =
        std::make_shared<CountingTransactionProvider>(resources->transactionProvider, open);

    auto standIn = std::make_shared<Auth::Test::StandInLeakedPasswordChecker>();
    standIn->onAsked = [open]() {
        EXPECT_EQ(*open, 0) << "the leak check waits on the network: no transaction may be open";
    };
    webApp.SetService<Auth::LeakedPasswordChecker>(standIn);
    return standIn;
}

}  // namespace Endpoints::Test
