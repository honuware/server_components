#include "util/mail/tenant_branding.h"

#include <string>

#include "sql_util/database_access/transaction.h"
#include "util/mail/mail_helper.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper.h"

namespace Mail {

MailAddress LoadSenderAddress(
    Secrets::SecretsHelper& secrets, Transaction& transaction) {
    return MailAddress{
        secrets.LookupSecret(transaction, Secrets::kMailSenderName),
        secrets.LookupSecret(transaction, Secrets::kMailSenderAddress)};
}

std::vector<std::string_view> TenantBrandingSecretKeys() {
    return {Secrets::kMailSenderName, Secrets::kMailSenderAddress,
            Secrets::kWebsiteAddressLogin};
}

TenantBranding TenantBrandingFromStored(const KeyValueTable& stored) {
    auto value = [&](std::string_view key) {
        auto it = stored.find(std::string(key));
        return it == stored.end() ? std::string() : it->second;
    };
    std::string senderName = value(Secrets::kMailSenderName);
    TenantBranding branding;
    // The studio name doubles as the From-header display name today; the
    // tenancy project can diverge them per-tenant.
    branding.studioName = senderName;
    branding.senderName = senderName;
    branding.senderAddress = value(Secrets::kMailSenderAddress);
    branding.websiteUrl = value(Secrets::kWebsiteAddressLogin);
    return branding;
}

TenantBranding LoadTenantBranding(
    Secrets::SecretsHelper& secrets, Transaction& transaction) {
    return TenantBrandingFromStored(
        secrets.LookupSecrets(transaction, TenantBrandingSecretKeys()));
}

}  // namespace Mail
