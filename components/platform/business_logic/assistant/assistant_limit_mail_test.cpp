#include "business_logic/assistant/assistant_limit_mail.h"

#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "util/clock.h"
#include "util/mail/mail_helper_test_util.h"

namespace Assistant {
namespace {

using ::testing::HasSubstr;

TEST(AssistantLimitMailTest, SaysWhoWhenAndFromWhatToWhat) {
    const ::Mail::MailMessage mail = MakeExtraChargeLimitMail({"Studio", "studio@example.com"},
        {"Bo", "bo@example.com"}, "Ann {email} Lee",
        Util::ParseIso8601Us("2026-12-23T18:05:00-08:00").value(), "America/Los_Angeles", 0, 2000);
    EXPECT_EQ(mail.GetSubject(), "The helpdesk's limit for extra messages is now 20.00 USD");
    const std::string body = mail.GetBodyText();
    EXPECT_THAT(body, HasSubstr("Ann {email} Lee changed the most"));
    EXPECT_THAT(body, HasSubstr("From: 0.00 USD\r\nTo: 20.00 USD\r\n"));
    EXPECT_THAT(body, HasSubstr("When: December 23, 2026 at 6:05 PM\r\n"));
}

// Can't deliver to `broken`.
class PickyMail : public ::Mail::Test::TestMailHelper {
public:
    void SendMail(const ::Mail::MailMessage& message) override {
        if (message.GetTo().front().address == broken) throw std::runtime_error("no such mailbox");
        if (message.GetTo().front().address == strange) throw 7;
        TestMailHelper::SendMail(message);
    }
    std::string broken = "broken@example.com";
    std::string strange = "strange@example.com";
};

TEST(AssistantLimitMailTest, OneThatFailsDoesntKeepItFromTheOtherAdmins) {
    std::vector<::Mail::MailMessage> messages;
    for (const char* to : {"first@example.com", "broken@example.com", "strange@example.com",
             "last@example.com"}) {
        messages.push_back(MakeExtraChargeLimitMail(
            {"Studio", "studio@example.com"}, {"An admin", to}, "Ann Lee", 0, "", 0, 2000));
    }
    const auto mail = std::make_shared<PickyMail>();
    EXPECT_NO_THROW(SendExtraChargeLimitMails(mail, messages));
    ASSERT_EQ(mail->GetMessages().size(), 2u);
    EXPECT_EQ(mail->GetMessages()[0].GetTo().front().address, "first@example.com");
    EXPECT_EQ(mail->GetMessages()[1].GetTo().front().address, "last@example.com");

    EXPECT_NO_THROW(SendExtraChargeLimitMails(nullptr, messages)) << "a site with no mail";
}

}  // namespace
}  // namespace Assistant
