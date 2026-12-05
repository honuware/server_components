#include "quick_account_welcome_mail.h"

#include "util/types.h"

namespace Auth {
namespace Mail {

namespace {

constexpr std::string_view kWelcomeMailTemplate =
R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
    <meta charset="UTF-8">
    <meta name="viewport" content="width=device-width, initial-scale=1.0">
    <title>Welcome to {studio_name}</title>
    <style>
{mail_base_styles}
        .details { background-color: {mail_surface_tint}; padding: 15px; margin: 15px 0; border-radius: 4px; }
        .password { letter-spacing: 1px; font-size: 18px; font-weight: bold; color: {mail_ink}; }
        .warning { color: #c53030; font-weight: bold; }
    </style>
</head>
<body>
    <div class="header">
        <h1>{studio_name}</h1>
        <h2>Welcome!</h2>
    </div>
    <div class="content">
        <p>Hello {first_name},</p>
        <p>An account has been created for you at {studio_name}. You can use it to view your bookings, manage your profile, and more.</p>
        <div class="details">
            <p><strong>Email:</strong> {email}</p>
            <p><strong>Temporary Password:</strong> <span class="password">{temporary_password}</span></p>
        </div>
        <p class="warning">Please change your password immediately after your first login.</p>
        <p>If you have any questions, please don't hesitate to contact us.</p>
    </div>
    <div class="footer">
        <p>{studio_name}</p>
    </div>
</body>
</html>
)HTML";

}  // namespace

std::string GenerateQuickAccountWelcomeBody(
    const QuickAccountWelcomeData& data,
    const ::Mail::MailBranding& branding) {
    KeyValueTable params;
    params["first_name"] = data.firstName;
    params["email"] = data.email;
    params["temporary_password"] = data.temporaryPassword;
    params["studio_name"] = branding.studioName;
    // Beta feedback 9.2: the studio's body font and theme colours, as every
    // app email has them since 5.11.
    ::Mail::AddMailLookParams(branding.look, params);

    return NormalizeCrLf(FormatString(kWelcomeMailTemplate, params));
}

}  // namespace Mail
}  // namespace Auth
