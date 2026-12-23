#pragma once

#include <string>
#include <string_view>

#include "util/mail/tenant_branding.h"

namespace Auth {
namespace Mail {

// What the owner of an address gets when somebody registers with it again.
// /api/register answers the same whether or not an address has an account, so
// this email is the only place that says so, and only its owner reads it.
//
// It quotes nothing from the request, nor the account's name: whoever is asking
// chose the one, and may have chosen the other.

// "You already have a {studio name} account".
std::string GenerateAccountExistsMailSubject(
    const ::Mail::TenantBranding& branding);

// `loginPath` is the SPA's sign-in route, appended to branding.websiteUrl
// (Secrets::kWebsiteLoginLink, normally "login/").
std::string GenerateAccountExistsMailBody(
    const ::Mail::TenantBranding& branding,
    std::string_view loginPath);

}  // namespace Mail
}  // namespace Auth
