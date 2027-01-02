#include "email_change_mail.h"

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include "util/mail/tenant_branding.h"
#include "util/types.h"

namespace Auth {
namespace Mail {
namespace {

using ::testing::HasSubstr;
using ::testing::Not;

// A deliberately non-Knotty-Yoga studio, as password_reset_mail_test does, to
// prove the branding is substituted rather than baked in.
::Mail::TenantBranding MakeBranding() {
    ::Mail::TenantBranding branding;
    branding.studioName = "Test Studio";
    branding.senderName = "Test Studio";
    branding.senderAddress = "sender@example.com";
    branding.websiteUrl = "https://example.com/";
    return branding;
}

EmailChangeMailData MakeData() {
    EmailChangeMailData data;
    data.firstName = "Alice";
    data.currentEmail = "alice@example.com";
    data.newEmail = "alice.new@example.org";
    data.secret = "AbC-123_xyz";
    data.confirmPath = "confirm-email-change";
    data.ttlHours = 24;
    return data;
}

constexpr std::string_view kExpectedConfirmBody =
R"(<!DOCTYPE html>
<html lang="en">
<head>
    <meta charset="UTF-8">
    <meta name="viewport" content="width=device-width, initial-scale=1.0">
    <title>Confirm your new Test Studio email address</title>
</head>
<body>
    <h1>Test Studio</h1>
    <p>Hello Alice,</p>
    <p>Someone asked to change the email address of the Test Studio account alice@example.com to this one, alice.new@example.org.</p>
    <p><a href="https://example.com/confirm-email-change?email=alice%40example.com&amp;new_email=alice.new%40example.org&amp;secret=AbC-123_xyz">Confirm your new email address</a></p>
    <p>This link expires in 24 hours and works once. Until it is followed, the account keeps its old address.</p>
    <p>If you didn't ask for this, ignore this email. Nothing has changed.</p>
</body>
</html>
)";

constexpr std::string_view kExpectedNoticeBody =
R"(<!DOCTYPE html>
<html lang="en">
<head>
    <meta charset="UTF-8">
    <meta name="viewport" content="width=device-width, initial-scale=1.0">
    <title>Your Test Studio email address was changed</title>
</head>
<body>
    <h1>Test Studio</h1>
    <p>Hello Alice,</p>
    <p>The email address of your Test Studio account was changed from alice@example.com to alice.new@example.org.</p>
    <p>If you didn't make this change, contact Test Studio right away.</p>
</body>
</html>
)";

constexpr std::string_view kExpectedAddressTakenBody =
R"(<!DOCTYPE html>
<html lang="en">
<head>
    <meta charset="UTF-8">
    <meta name="viewport" content="width=device-width, initial-scale=1.0">
    <title>Your Test Studio account has not changed</title>
</head>
<body>
    <h1>Test Studio</h1>
    <p>Hello,</p>
    <p>Someone asked to move their Test Studio account to this email address, but it already has an account of its own. Nothing about your account has changed, and there is nothing you need to do.</p>
    <p>If it was you, use a different address for the other account.</p>
</body>
</html>
)";

void ExpectCrLfOnly(const std::string& body) {
    // mailio rejects a bare \n.
    for (size_t i = 0; i < body.size(); ++i) {
        if (body[i] == '\n') {
            ASSERT_GT(i, 0u);
            EXPECT_EQ(body[i - 1], '\r') << "bare \\n at offset " << i;
        }
    }
}

TEST(EmailChangeMailTest, ConfirmBodyMatchesTheTemplate) {
    EXPECT_EQ(GenerateEmailChangeConfirmMailBody(MakeData(), MakeBranding()),
              NormalizeCrLf(kExpectedConfirmBody));
}

TEST(EmailChangeMailTest, NoticeBodyMatchesTheTemplate) {
    EXPECT_EQ(GenerateEmailChangedNoticeBody(
                  "Alice", "alice@example.com", "alice.new@example.org", MakeBranding()),
              NormalizeCrLf(kExpectedNoticeBody));
}

TEST(EmailChangeMailTest, AddressTakenBodyMatchesTheTemplate) {
    EXPECT_EQ(GenerateEmailChangeAddressTakenMailBody(MakeBranding()),
              NormalizeCrLf(kExpectedAddressTakenBody));
}

TEST(EmailChangeMailTest, AddressTakenMailEscapesTheStudiosNameInItsBodyOnly) {
    ::Mail::TenantBranding branding = MakeBranding();
    branding.studioName = "Stretch & Co";
    EXPECT_THAT(GenerateEmailChangeAddressTakenMailBody(branding),
                HasSubstr("<h1>Stretch &amp; Co</h1>"));
    EXPECT_EQ(GenerateEmailChangeAddressTakenMailSubject(branding),
              "Your Stretch & Co account has not changed");
}

TEST(EmailChangeMailTest, TypedTextIsShownAsTypedInBothBodies) {
    const std::string typed = "<a href=\"x\">Pay</a> & co";
    const std::string shown = "&lt;a href=&quot;x&quot;&gt;Pay&lt;/a&gt; &amp; co";
    EmailChangeMailData data = MakeData();
    data.firstName = typed;
    data.currentEmail = typed;
    data.newEmail = typed;

    for (const std::string& body : {
             GenerateEmailChangeConfirmMailBody(data, MakeBranding()),
             GenerateEmailChangedNoticeBody(typed, typed, typed, MakeBranding())}) {
        EXPECT_THAT(body, HasSubstr("Hello " + shown + ","));
        EXPECT_THAT(body, HasSubstr(shown + " to "));
        EXPECT_THAT(body, Not(HasSubstr("<a href=\"x\">")));
    }
}

TEST(EmailChangeMailTest, BodiesUseCrLfLineEndings) {
    ExpectCrLfOnly(GenerateEmailChangeConfirmMailBody(MakeData(), MakeBranding()));
    ExpectCrLfOnly(GenerateEmailChangedNoticeBody(
        "Alice", "alice@example.com", "alice.new@example.org", MakeBranding()));
}

TEST(EmailChangeMailTest, SubjectsNameTheStudio) {
    EXPECT_EQ(GenerateEmailChangeConfirmMailSubject(MakeBranding()),
              "Confirm your new Test Studio email address");
    EXPECT_EQ(GenerateEmailChangeAddressTakenMailSubject(MakeBranding()),
              "Your Test Studio account has not changed");
    EXPECT_EQ(GenerateEmailChangedNoticeSubject(MakeBranding()),
              "Your Test Studio email address was changed");
}

TEST(EmailChangeMailTest, ConfirmBodyQuotesTheLinksLifetime) {
    EmailChangeMailData data = MakeData();
    data.ttlHours = 3;
    EXPECT_THAT(GenerateEmailChangeConfirmMailBody(data, MakeBranding()),
                HasSubstr("expires in 3 hours"));
}

TEST(EmailChangeMailTest, BrandingAndRouteAreSubstituted) {
    ::Mail::TenantBranding branding = MakeBranding();
    branding.studioName = "Another Studio";
    branding.websiteUrl = "https://other.example.net/";
    EmailChangeMailData data = MakeData();
    data.confirmPath = "account/confirm";

    const std::string body = GenerateEmailChangeConfirmMailBody(data, branding);
    EXPECT_THAT(body, HasSubstr("<h1>Another Studio</h1>"));
    EXPECT_THAT(body, HasSubstr("https://other.example.net/account/confirm?email="));
    EXPECT_THAT(body, Not(HasSubstr("Test Studio")));
    EXPECT_THAT(body, Not(HasSubstr("Knotty")));
    EXPECT_THAT(body, Not(HasSubstr("knottyyoga")));
}

TEST(EmailChangeMailTest, LinkEncodesPlusAddressedEmails) {
    EXPECT_EQ(BuildEmailChangeLink(
                  "https://example.com/", "confirm-email-change",
                  "mason+old@example.com", "mason+new@example.com", "AbC-123_xyz"),
              "https://example.com/confirm-email-change"
              "?email=mason%2Bold%40example.com"
              "&new_email=mason%2Bnew%40example.com&secret=AbC-123_xyz");
}

}  // namespace
}  // namespace Mail
}  // namespace Auth
