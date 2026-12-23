#include "business_logic/assistant/assistant_limit_mail.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "util/clock.h"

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

}  // namespace
}  // namespace Assistant
