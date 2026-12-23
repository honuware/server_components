#include "account_exists_mail.h"

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include "util/mail/tenant_branding.h"
#include "util/types.h"

namespace Auth {
namespace Mail {
namespace {

using ::testing::HasSubstr;
using ::testing::Not;

::Mail::TenantBranding MakeBranding() {
    ::Mail::TenantBranding branding;
    branding.studioName = "Test Studio";
    branding.senderName = "Test Studio";
    branding.senderAddress = "sender@example.com";
    branding.websiteUrl = "https://example.com/";
    return branding;
}

constexpr std::string_view kExpectedBody =
R"(<!DOCTYPE html>
<html lang="en">
<head>
    <meta charset="UTF-8">
    <meta name="viewport" content="width=device-width, initial-scale=1.0">
    <title>You already have a Test Studio account</title>
</head>
<body>
    <h1>Test Studio</h1>
    <p>Hello,</p>
    <p>Someone asked for a new Test Studio account with this email address, but it already has one. Nothing about your account has changed.</p>
    <p>If it was you, <a href="https://example.com/login/">sign in</a> with the password you have. If you've forgotten it, or never finished setting up your account, reset your password from the sign-in page.</p>
    <p>If it wasn't you, ignore this email.</p>
</body>
</html>
)";

TEST(AccountExistsMailTest, BodyMatchesTheTemplate) {
    // With CRLF line endings: mailio rejects a bare \n.
    EXPECT_EQ(GenerateAccountExistsMailBody(MakeBranding(), "login/"),
              NormalizeCrLf(kExpectedBody));
}

TEST(AccountExistsMailTest, SubjectNamesTheStudio) {
    EXPECT_EQ(GenerateAccountExistsMailSubject(MakeBranding()),
              "You already have a Test Studio account");
}

TEST(AccountExistsMailTest, BrandingAndRouteAreSubstituted) {
    ::Mail::TenantBranding branding = MakeBranding();
    branding.studioName = "Another Studio";
    branding.websiteUrl = "https://other.example.net/";

    const std::string body = GenerateAccountExistsMailBody(branding, "account/sign-in");
    EXPECT_THAT(body, HasSubstr("<h1>Another Studio</h1>"));
    EXPECT_THAT(body, HasSubstr("href=\"https://other.example.net/account/sign-in\""));
    EXPECT_THAT(body, Not(HasSubstr("Test Studio")));
    EXPECT_THAT(body, Not(HasSubstr("Knotty")));
}

}  // namespace
}  // namespace Mail
}  // namespace Auth
