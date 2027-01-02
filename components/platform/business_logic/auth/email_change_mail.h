#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "util/mail/tenant_branding.h"

namespace Auth {
namespace Mail {

// Security finding S3: the mails of a change of email address. Brand-free
// like the other framework mails: the studio name and the site address come
// from the app-supplied TenantBranding.
struct EmailChangeMailData {
    std::string firstName;
    // The account's address as stored now, and the one asked for. Not
    // encoded; the link builder does that.
    std::string currentEmail;
    std::string newEmail;
    // The base64 secret. Not encoded either.
    std::string secret;
    // The SPA route the link opens, appended to branding.websiteUrl
    // (Secrets::kWebsiteEmailChangeLink, normally "confirm-email-change").
    std::string confirmPath;
    // How long the link works, quoted in the body.
    int64_t ttlHours = 24;
};

// "{websiteUrl}{confirmPath}?email=…&new_email=…&secret=…", each value
// percent-encoded for a query string (a plus-addressed email survives).
std::string BuildEmailChangeLink(
    std::string_view websiteUrl,
    std::string_view confirmPath,
    std::string_view currentEmail,
    std::string_view newEmail,
    std::string_view secret);

// To the NEW address: "Confirm your new {studio name} email address".
std::string GenerateEmailChangeConfirmMailSubject(
    const ::Mail::TenantBranding& branding);
std::string GenerateEmailChangeConfirmMailBody(
    const EmailChangeMailData& data,
    const ::Mail::TenantBranding& branding);

// To the new address INSTEAD, when it already has an account: "Your {studio
// name} account has not changed". EmailChangeHelper::RequestChange answers the
// same whether or not it has one, so only its owner reads that it does. Like
// account_exists_mail.h it has nothing of whoever asked, nor the owner's name.
std::string GenerateEmailChangeAddressTakenMailSubject(
    const ::Mail::TenantBranding& branding);
std::string GenerateEmailChangeAddressTakenMailBody(
    const ::Mail::TenantBranding& branding);

// To the OLD address once the change is made: "Your {studio name} email
// address was changed".
std::string GenerateEmailChangedNoticeSubject(
    const ::Mail::TenantBranding& branding);
std::string GenerateEmailChangedNoticeBody(
    std::string_view firstName,
    std::string_view oldEmail,
    std::string_view newEmail,
    const ::Mail::TenantBranding& branding);

}  // namespace Mail
}  // namespace Auth
