#include "account_exists_mail.h"

#include "util/types.h"

namespace Auth {
namespace Mail {

namespace {

constexpr std::string_view kSubjectTemplate = "You already have a {studio_name} account";

constexpr std::string_view kBodyTemplate =
R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
    <meta charset="UTF-8">
    <meta name="viewport" content="width=device-width, initial-scale=1.0">
    <title>You already have a {studio_name} account</title>
</head>
<body>
    <h1>{studio_name}</h1>
    <p>Hello,</p>
    <p>Someone asked for a new {studio_name} account with this email address, but it already has one. Nothing about your account has changed.</p>
    <p>If it was you, <a href="{login_link}">sign in</a> with the password you have. If you've forgotten it, or never finished setting up your account, reset your password from the sign-in page.</p>
    <p>If it wasn't you, ignore this email.</p>
</body>
</html>
)HTML";

}  // namespace

std::string GenerateAccountExistsMailSubject(
    const ::Mail::TenantBranding& branding) {
    KeyValueTable params;
    params["studio_name"] = branding.studioName;
    return FormatString(kSubjectTemplate, params);
}

std::string GenerateAccountExistsMailBody(
    const ::Mail::TenantBranding& branding,
    std::string_view loginPath) {
    KeyValueTable params;
    params["studio_name"] = branding.studioName;
    params["login_link"] = branding.websiteUrl + std::string(loginPath);
    return NormalizeCrLf(FormatString(kBodyTemplate, params));
}

}  // namespace Mail
}  // namespace Auth
