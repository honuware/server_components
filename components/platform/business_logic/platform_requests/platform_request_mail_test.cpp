#include "business_logic/platform_requests/platform_request_mail.h"

#include <sstream>
#include <stdexcept>
#include <string>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

namespace PlatformRequests {
namespace {

using ::testing::HasSubstr;
using ::testing::Not;

::Mail::MailMessage MailFor(
    const std::string& status, const std::string& words, const std::string& answer) {
    return MakeAnswerMail({"The Platform", "platform@example.com"},
        {{"status", status}, {"words", words}, {"answer", answer}, {"sender_name", "Sam Staff"},
            {"sender_email", "sam@example.com"}});
}

TEST(PlatformRequestsMailTest, EachAnswerSaysWhatWasAskedAndWhatBecameOfIt) {
    const ::Mail::MailMessage reply = MailFor("answered", "Can I close?\nFor a day?", "Open Closures.");
    EXPECT_EQ(reply.GetFrom().address, "platform@example.com");
    ASSERT_EQ(reply.GetTo().size(), 1u);
    EXPECT_EQ(reply.GetTo()[0].address, "sam@example.com");
    EXPECT_THAT(reply.GetSubject(), HasSubstr("reply to your question"));
    EXPECT_THAT(reply.GetBodyText(), HasSubstr("Hello Sam Staff,\r\n"));
    EXPECT_THAT(reply.GetBodyText(), HasSubstr("> Can I close?\r\n> For a day?\r\n"));
    EXPECT_THAT(reply.GetBodyText(), HasSubstr("Open Closures.\r\n"));

    const ::Mail::MailMessage approved = MailFor("approved", "Dark mode", "");
    EXPECT_THAT(approved.GetSubject(), HasSubstr("approved"));
    EXPECT_THAT(approved.GetBodyText(), HasSubstr("> Dark mode"));

    const ::Mail::MailMessage declined = MailFor("declined", "Dark mode", "Too few ask for it.");
    EXPECT_THAT(declined.GetSubject(), HasSubstr("declined"));
    EXPECT_THAT(declined.GetBodyText(), HasSubstr("Too few ask for it."));

    EXPECT_THROW(MailFor("new", "Dark mode", ""), std::invalid_argument);
}

TEST(PlatformRequestsMailTest, WhatPeopleTypedIsKeptAsTheyTypedItOnShortLines) {
    std::string words = "<b>{answer}</b> {sender_name}";
    for (int i = 0; i < 100; ++i) words += " caf\xC3\xA9";
    const std::string body = MailFor("answered", words, std::string(200, 'x') + " end").GetBodyText();
    EXPECT_THAT(body, HasSubstr("> <b>{answer}</b> {sender_name} caf\xC3\xA9"));
    EXPECT_THAT(body, HasSubstr("\r\n" + std::string(200, 'x') + "\r\nend\r\n")) << "a long word is whole";
    EXPECT_THAT(body, Not(HasSubstr("\n\n")));
    std::istringstream lines(body);
    int cafes = 0;
    for (std::string line; std::getline(lines, line);) {
        if (line.find('x') == std::string::npos) EXPECT_LE(line.size(), 80u) << line;
        for (size_t at = 0; (at = line.find("caf\xC3\xA9", at)) != std::string::npos; ++at) ++cafes;
    }
    EXPECT_EQ(cafes, 100) << "no word is lost or cut in two";
}

}  // namespace
}  // namespace PlatformRequests
