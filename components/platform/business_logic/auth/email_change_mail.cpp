#include "email_change_mail.h"

#include "util/html_escape.h"
#include "util/types.h"

namespace Auth {
namespace Mail {

namespace {

constexpr std::string_view kConfirmSubjectTemplate =
    "Confirm your new {studio_name} email address";

constexpr std::string_view kAddressTakenSubjectTemplate =
    "Your {studio_name} account has not changed";

constexpr std::string_view kNoticeSubjectTemplate =
    "Your {studio_name} email address was changed";

constexpr std::string_view kLinkTemplate =
    "{website_url}{confirm_path}?email={email}&new_email={new_email}&secret={secret}";

constexpr std::string_view kConfirmBodyTemplate =
R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
    <meta charset="UTF-8">
    <meta name="viewport" content="width=device-width, initial-scale=1.0">
    <title>Confirm your new {studio_name} email address</title>
</head>
<body>
    <h1>{studio_name}</h1>
    <p>Hello {first_name},</p>
    <p>Someone asked to change the email address of the {studio_name} account {current_email} to this one, {new_email}.</p>
    <p><a href="{confirm_link}">Confirm your new email address</a></p>
    <p>This link expires in {ttl_hours} hours and works once. Until it is followed, the account keeps its old address.</p>
    <p>If you didn't ask for this, ignore this email. Nothing has changed.</p>
</body>
</html>
)HTML";

constexpr std::string_view kAddressTakenBodyTemplate =
R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
    <meta charset="UTF-8">
    <meta name="viewport" content="width=device-width, initial-scale=1.0">
    <title>Your {studio_name} account has not changed</title>
</head>
<body>
    <h1>{studio_name}</h1>
    <p>Hello,</p>
    <p>Someone asked to move their {studio_name} account to this email address, but it already has an account of its own. Nothing about your account has changed, and there is nothing you need to do.</p>
    <p>If it was you, use a different address for the other account.</p>
</body>
</html>
)HTML";

constexpr std::string_view kNoticeBodyTemplate =
R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
    <meta charset="UTF-8">
    <meta name="viewport" content="width=device-width, initial-scale=1.0">
    <title>Your {studio_name} email address was changed</title>
</head>
<body>
    <h1>{studio_name}</h1>
    <p>Hello {first_name},</p>
    <p>The email address of your {studio_name} account was changed from {old_email} to {new_email}.</p>
    <p>If you didn't make this change, contact {studio_name} right away.</p>
</body>
</html>
)HTML";

}  // namespace

std::string BuildEmailChangeLink(
    std::string_view websiteUrl,
    std::string_view confirmPath,
    std::string_view currentEmail,
    std::string_view newEmail,
    std::string_view secret) {
    KeyValueTable params;
    params["website_url"] = std::string(websiteUrl);
    params["confirm_path"] = std::string(confirmPath);
    params["email"] = URLEncodeQueryValue(currentEmail);
    params["new_email"] = URLEncodeQueryValue(newEmail);
    params["secret"] = URLEncodeQueryValue(secret);
    return FormatString(kLinkTemplate, params);
}

std::string GenerateEmailChangeConfirmMailSubject(
    const ::Mail::TenantBranding& branding) {
    KeyValueTable params;
    params["studio_name"] = branding.studioName;
    return FormatString(kConfirmSubjectTemplate, params);
}

std::string GenerateEmailChangeConfirmMailBody(
    const EmailChangeMailData& data,
    const ::Mail::TenantBranding& branding) {
    KeyValueTable params;
    params["studio_name"] = branding.studioName;
    params["first_name"] = data.firstName;
    params["current_email"] = data.currentEmail;
    params["new_email"] = data.newEmail;
    params["confirm_link"] = BuildEmailChangeLink(
        branding.websiteUrl, data.confirmPath,
        data.currentEmail, data.newEmail, data.secret);
    params["ttl_hours"] = std::to_string(data.ttlHours);
    return NormalizeCrLf(FormatHtml(kConfirmBodyTemplate, params));
}

std::string GenerateEmailChangeAddressTakenMailSubject(
    const ::Mail::TenantBranding& branding) {
    KeyValueTable params;
    params["studio_name"] = branding.studioName;
    return FormatString(kAddressTakenSubjectTemplate, params);
}

std::string GenerateEmailChangeAddressTakenMailBody(
    const ::Mail::TenantBranding& branding) {
    KeyValueTable params;
    params["studio_name"] = branding.studioName;
    return NormalizeCrLf(FormatHtml(kAddressTakenBodyTemplate, params));
}

std::string GenerateEmailChangedNoticeSubject(
    const ::Mail::TenantBranding& branding) {
    KeyValueTable params;
    params["studio_name"] = branding.studioName;
    return FormatString(kNoticeSubjectTemplate, params);
}

std::string GenerateEmailChangedNoticeBody(
    std::string_view firstName,
    std::string_view oldEmail,
    std::string_view newEmail,
    const ::Mail::TenantBranding& branding) {
    KeyValueTable params;
    params["studio_name"] = branding.studioName;
    params["first_name"] = std::string(firstName);
    params["old_email"] = std::string(oldEmail);
    params["new_email"] = std::string(newEmail);
    return NormalizeCrLf(FormatHtml(kNoticeBodyTemplate, params));
}

}  // namespace Mail
}  // namespace Auth
