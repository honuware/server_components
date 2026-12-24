#include "mail_helper.h"

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include <algorithm>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "mail_helper_test_util.h"
#include "test/src/util/database_test_helper.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"
#include "util/types.h"

namespace Mail {
namespace {

// ---- Reading a formatted message back, without mailio ----------------------

// The value of the header `name` in a formatted message, still folded.
std::string HeaderValue(const std::string& text, const std::string& name) {
    const std::string headers = "\r\n" + text.substr(0, text.find("\r\n\r\n") + 2);
    size_t start = headers.find("\r\n" + name + ": ");
    if (start == std::string::npos) {
        ADD_FAILURE() << "no " << name << " header in:\n" << text;
        return "";
    }
    start += name.size() + 4;
    size_t end = headers.find("\r\n", start);
    // A line that starts with a space carries the header on.
    while (end + 2 < headers.size() && headers[end + 2] == ' ') {
        end = headers.find("\r\n", end + 2);
    }
    return headers.substr(start, end - start);
}

std::string DecodeBase64(std::string_view encoded) {
    const std::string_view alphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string decoded;
    unsigned int bits = 0;
    int bitCount = 0;
    for (char c : encoded) {
        if (c == '=') break;
        const size_t value = alphabet.find(c);
        if (value == std::string_view::npos) {
            ADD_FAILURE() << "not base64: " << encoded;
            return "";
        }
        bits = (bits << 6) | static_cast<unsigned int>(value);
        bitCount += 6;
        if (bitCount >= 8) {
            bitCount -= 8;
            decoded += static_cast<char>((bits >> bitCount) & 0xFF);
        }
    }
    return decoded;
}

// True when `text` starts and ends on whole UTF-8 characters.
bool IsWholeUtf8(std::string_view text) {
    size_t i = 0;
    while (i < text.size()) {
        const unsigned char lead = static_cast<unsigned char>(text[i]);
        const size_t length = lead < 0x80 ? 1
            : (lead & 0xE0) == 0xC0 ? 2
            : (lead & 0xF0) == 0xE0 ? 3
            : (lead & 0xF8) == 0xF0 ? 4 : 0;
        if (length == 0 || i + length > text.size()) return false;
        for (size_t j = 1; j < length; ++j) {
            if ((static_cast<unsigned char>(text[i + j]) & 0xC0) != 0x80) return false;
        }
        i += length;
    }
    return true;
}

// The name a mail program shows for a header of RFC 2047 encoded words and then
// `address`, checking what the RFC asks of each word on the way: 75 characters
// at most, holding whole characters, with only white space between two words.
std::string ShownName(const std::string& header, const std::string& address) {
    const std::string addressPart = "<" + address + ">";
    if (!header.ends_with(addressPart)) {
        ADD_FAILURE() << "no " << addressPart << " at the end of: " << header;
        return "";
    }
    const std::string words = header.substr(0, header.size() - addressPart.size());
    const std::string prefix = "=?UTF-8?B?";
    std::string name;
    size_t at = 0;
    while ((at = words.find_first_not_of(" \r\n", at)) != std::string::npos) {
        const size_t end = (std::min)(words.find_first_of(" \r\n", at), words.size());
        const std::string word = words.substr(at, end - at);
        if (word.size() < prefix.size() + 2 || !word.starts_with(prefix) ||
            !word.ends_with("?=")) {
            ADD_FAILURE() << "not an encoded word: " << word;
            return "";
        }
        EXPECT_LE(word.size(), 75u) << word;
        const std::string part = DecodeBase64(std::string_view(word).substr(
            prefix.size(), word.size() - prefix.size() - 2));
        EXPECT_TRUE(IsWholeUtf8(part)) << "a character is cut in two at: " << word;
        name += part;
        at = end;
    }
    return name;
}

// Checks that every line of a header, the last one too, is within the 76
// characters RFC 2047 allows a line with an encoded word.
void ExpectLinesWithinLimit(const std::string& headerName, const std::string& header) {
    const std::string lines = headerName + ": " + header;
    size_t start = 0;
    while (start < lines.size()) {
        const size_t end = (std::min)(lines.find("\r\n", start), lines.size());
        EXPECT_LE(end - start, 76u) << lines.substr(start, end - start);
        start = end + 2;
    }
}

MailMessage MessageBetween(const std::string& fromName, const std::string& toName) {
    MailMessage message(MailAddress{ fromName, "from@example.com" },
                        MailAddress{ toName, "to@example.com" });
    message.SetSubject("Hello");
    message.SetBodyText("The body");
    return message;
}

std::string RecipientHeader(const std::string& name) {
    return HeaderValue(MailMessageText(MessageBetween("Studio", name)), "To");
}

std::string SenderHeader(const std::string& name) {
    return HeaderValue(MailMessageText(MessageBetween(name, "Pat")), "From");
}

// UTF-8 bytes, so that no compiler's own character set changes them: Jose Lee,
// shalom in Hebrew, an emoji, then the two plain characters mailio refuses.
const char* const kNamesToEncode[] = {
    "Jos\xC3\xA9 Lee",
    "\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D",
    "Sam \xF0\x9F\xA7\x98",
    "Bob \"The\" Bo",
    "Back\\slash",
};

TEST(MailHelperTest, RecipientNameOfAnyCharactersIsShownAsTyped) {
    for (const std::string name : kNamesToEncode) {
        SCOPED_TRACE(name);
        std::string header;
        ASSERT_NO_THROW(header = RecipientHeader(name));
        EXPECT_EQ(ShownName(header, "to@example.com"), name);
    }
}

TEST(MailHelperTest, SenderNameOfAnyCharactersIsShownAsTyped) {
    for (const std::string name : kNamesToEncode) {
        SCOPED_TRACE(name);
        std::string header;
        ASSERT_NO_THROW(header = SenderHeader(name));
        EXPECT_EQ(ShownName(header, "from@example.com"), name);
    }
}

TEST(MailHelperTest, EachRecipientNameIsEncodedOnItsOwn) {
    MailMessage message(MailAddress{ "Studio", "from@example.com" },
        MailAddressList{ { "Pat", "pat@example.com" },
                         { "Jos\xC3\xA9", "jose@example.com" } });
    message.SetSubject("Hello");
    message.SetBodyText("The body");
    std::string header;
    ASSERT_NO_THROW(header = HeaderValue(MailMessageText(message), "To"));
    const std::string first = "Pat <pat@example.com>,";
    ASSERT_TRUE(header.starts_with(first)) << header;
    EXPECT_EQ(ShownName(header.substr(first.size()), "jose@example.com"), "Jos\xC3\xA9");
}

// A name too long for one encoded word is cut between characters, wherever its
// two, three and four byte characters fall, and no line passes RFC 2047's 76.
TEST(MailHelperTest, LongNameIsCutBetweenCharacters) {
    // Hebrew, Katakana and an emoji: two, three and four bytes each.
    for (const std::string character : { "\xD7\xA9", "\xE3\x83\xA8", "\xF0\x9F\xA7\x98" }) {
        for (const std::string start : { "", "a", "ab", "abc" }) {
            std::string name = start;
            for (int i = 0; i < 100; ++i) name += character;
            SCOPED_TRACE(name);
            std::string header;
            ASSERT_NO_THROW(header = SenderHeader(name));
            EXPECT_EQ(ShownName(header, "from@example.com"), name);

            ExpectLinesWithinLimit("From", header);
            EXPECT_NE(header.find("\r\n"), std::string::npos)
                << "the name was not folded";
        }
    }
}

// The address goes on the line of the last encoded word only when it fits.
TEST(MailHelperTest, AddressAfterEncodedNameKeepsLinesWithinLimit) {
    for (size_t letters = 1; letters <= 43; ++letters) {
        std::string name;
        for (size_t i = 0; i < letters; ++i) name += "\xD7\xA9";
        for (size_t addressSize = 13; addressSize <= 60; ++addressSize) {
            SCOPED_TRACE(testing::Message() << letters << " letters, address of " << addressSize);
            const std::string address =
                std::string(addressSize - 12, 'a') + "@example.com";
            MailMessage message(MailAddress{ name, address },
                MailAddressList{ { name, address }, { name, address } });
            message.SetSubject("Hello");
            message.SetBodyText("The body");
            std::string text;
            ASSERT_NO_THROW(text = MailMessageText(message));

            const std::string from = HeaderValue(text, "From");
            ExpectLinesWithinLimit("From", from);
            EXPECT_EQ(ShownName(from, address), name);

            const std::string to = HeaderValue(text, "To");
            ExpectLinesWithinLimit("To", to);
            const size_t comma = to.find(',');
            ASSERT_NE(comma, std::string::npos) << to;
            EXPECT_EQ(ShownName(to.substr(0, comma), address), name);
            EXPECT_EQ(ShownName(to.substr(comma + 1), address), name);
        }
    }
    EXPECT_EQ(RecipientHeader("Jos\xC3\xA9 Lee").find("\r\n"), std::string::npos)
        << "a short name and its address belong on one line";
}

// An address can't start another header or SMTP command. mailio checks only an
// address that is all ASCII, so each of these has a letter that isn't.
TEST(MailHelperTest, AddressThatCouldEndItselfIsRefused) {
    const std::string start = "\xC3\xA9@example.com";
    for (const std::string& address : {
             start + ">\r\nBcc: <all@example.com", start + "\r\nDATA",
             start + "\n", start + "\r", start + std::string("\0", 1),
             start + ">", "<" + start, start + " x", start + "\t",
             start + ",all@example.com", start + "\x7F" }) {
        SCOPED_TRACE(testing::PrintToString(address));
        MailMessage toIt(MailAddress{ "Studio", "from@example.com" },
                         MailAddress{ "Pat", address });
        toIt.SetSubject("Hello");
        toIt.SetBodyText("The body");
        EXPECT_THROW(MailMessageText(toIt), std::invalid_argument);

        MailMessage fromIt(MailAddress{ "Studio", address },
                           MailAddress{ "Pat", "to@example.com" });
        fromIt.SetSubject("Hello");
        fromIt.SetBodyText("The body");
        EXPECT_THROW(MailMessageText(fromIt), std::invalid_argument);
    }
}

// An address with an accent, and every sign mailio takes in one, goes out as it is.
TEST(MailHelperTest, AddressMailioTakesIsUnchanged) {
    for (const std::string address :
         { "jos\xC3\xA9@example.com", "a!#$%&'*+-./=?^_`{|}~Z9@example.com" }) {
        SCOPED_TRACE(address);
        MailMessage message(MailAddress{ "Studio", "from@example.com" },
                            MailAddress{ "Pat", address });
        message.SetSubject("Hello");
        message.SetBodyText("The body");
        std::string text;
        ASSERT_NO_THROW(text = MailMessageText(message));
        EXPECT_EQ(HeaderValue(text, "To"), "Pat <" + address + ">");
    }
}

// A name can't start another header: each run of line breaks and NULs in it is
// one space, whether or not the rest of the name needs encoding.
TEST(MailHelperTest, LineBreakInNameBecomesASpace) {
    for (const std::string lineBreak :
         { std::string("\r\n"), std::string("\n"), std::string("\r"),
           std::string("\0", 1), std::string("\r\n\0\n", 4) }) {
        std::string text;
        ASSERT_NO_THROW(text = MailMessageText(MessageBetween(
            "Studio" + lineBreak + "Bcc: all@example.com",
            "Jos\xC3\xA9" + lineBreak + "Bcc: all@example.com")));
        EXPECT_EQ(text.find("\r\nBcc:"), std::string::npos) << text;
        EXPECT_EQ(text.find('\0'), std::string::npos);
        EXPECT_EQ(HeaderValue(text, "From"),
                  "\"Studio Bcc: all@example.com\" <from@example.com>");
        EXPECT_EQ(ShownName(HeaderValue(text, "To"), "to@example.com"),
                  "Jos\xC3\xA9 Bcc: all@example.com");
    }
}

// Every name mailio takes goes out just as it did before names were encoded.
TEST(MailHelperTest, PlainNameIsNotEncoded) {
    EXPECT_EQ(RecipientHeader("Pat Lee"), "Pat Lee <to@example.com>");
    EXPECT_EQ(SenderHeader("Pat Lee"), "Pat Lee <from@example.com>");
    EXPECT_EQ(RecipientHeader("A\tB"), "A\tB <to@example.com>");
    EXPECT_EQ(RecipientHeader(""), "<to@example.com>");
    EXPECT_EQ(RecipientHeader("O'Brien-Lee, Jr."),
              "\"O'Brien-Lee, Jr.\" <to@example.com>");
    const std::string punctuation = "!#$%&'()*+,-.@/:;<=>?[]^_`{|}~";
    EXPECT_EQ(RecipientHeader(punctuation), "\"" + punctuation + "\" <to@example.com>");
}

TEST(MailHelperTest, MailMessageTextHasSubjectBodyAndAttachments) {
    MailMessage message = MessageBetween("Studio", "Pat");
    std::string text = MailMessageText(message);
    EXPECT_EQ(HeaderValue(text, "Subject"), "Hello");
    EXPECT_THAT(HeaderValue(text, "Content-Type"), testing::HasSubstr("text/plain"));
    EXPECT_THAT(text, testing::HasSubstr("The body"));

    message.SetBodyHtml("<p>The page</p>");
    text = MailMessageText(message);
    EXPECT_THAT(HeaderValue(text, "Content-Type"), testing::HasSubstr("text/html"));
    EXPECT_THAT(text, testing::HasSubstr("<p>The page</p>"));
    EXPECT_THAT(text, testing::Not(testing::HasSubstr("The body")));

    message.AddAttachment("booking.ics", "BEGIN:VCALENDAR\r\nEND:VCALENDAR\r\n", "calendar");
    text = MailMessageText(message);
    EXPECT_THAT(text, testing::HasSubstr("<p>The page</p>"));
    EXPECT_THAT(text, testing::HasSubstr("booking.ics"));
}

// Phase 9.3: this test used to authenticate to Gmail and send a REAL message on
// every full-suite run — a ~1.7 s live SMTP round trip that made the unit suite
// depend on network egress, on a third party's availability, and on a shared
// credential. It now drives the same composition through the TestMailHelper
// double and asserts what the live send could only assume: that the message
// reaches the transport with the right sender, recipient, subject and
// CRLF-correct body. Genuine sending stays on the test helper's
// --send_real_email path.
TEST(MailHelperTest, SendMessageReachesTransportWithComposedContent) {
    Mail::Test::TestMailHelperPtr mailHelper = Mail::Test::MakeTestMailHelper();
    MailAddress from{ "Knotty Yoga", "knottyyogaandspa@gmail.com" };
    MailAddress to{ "Mason Bendixen", "masonbendixen@hotmail.com" };
    MailMessage message(from, to);
    message.SetSubject("Test Subject");
    message.SetBodyText("This is a test email body.");
    message.SetBodyHtml(NormalizeCrLf(
        "<h1>This is a test email body.</h1>\n<p>The body!</p>"));

    EXPECT_NO_THROW(mailHelper->SendMail(message));

    ASSERT_EQ(mailHelper->GetMessages().size(), 1u);
    const MailMessage& sent = mailHelper->GetMessages()[0];
    EXPECT_EQ(sent.GetFrom().address, "knottyyogaandspa@gmail.com");
    ASSERT_EQ(sent.GetTo().size(), 1u);
    EXPECT_EQ(sent.GetTo()[0].address, "masonbendixen@hotmail.com");
    EXPECT_EQ(sent.GetSubject(), "Test Subject");
    EXPECT_EQ(sent.GetBodyText(), "This is a test email body.");

    // mailio rejects a bare LF, so every newline must reach the transport
    // CRLF-normalized. Asserting the property rather than a fixed string, so
    // this keeps holding if the body content changes.
    const std::string& html = sent.GetBodyHtml();
    ASSERT_FALSE(html.empty());
    for (size_t i = 0; i < html.size(); ++i) {
        if (html[i] != '\n') continue;
        ASSERT_GT(i, 0u) << "body starts with a bare LF";
        EXPECT_EQ(html[i - 1], '\r') << "bare LF at offset " << i;
    }
}

// Phase 9.2: the framework ships an EMPTY default for mail_app_password so no
// live credential sits in this public repo. This is the regression guard — it
// fails the moment someone re-adds a literal for the convenience of making
// every test send mail with no configuration.
TEST(MailHelperTest, FrameworkShipsNoMailPasswordDefault) {
    auto secrets = Secrets::Test::MakeTestSecretsHelper();
    EXPECT_EQ(secrets->LookupSecretTest(Secrets::kMailAppPassword), "")
        << "A real credential must never be a compiled-in default — see "
           "util/secrets/CLAUDE.md";
}

// ...and the consequence of that empty default: a clean, diagnosable failure
// rather than handing an empty password to the SMTP server, which mailio would
// surface as an opaque authentication error far from the actual cause.
TEST(MailHelperTest, MakeMailHelperFailsLoudWhenPasswordMissing) {
    auto secrets = Secrets::Test::MakeTestSecretsHelper();
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MakeMailHelperFailsLoudWhenPasswordMissing",
        [&](Transaction& transaction) {
            try {
                MakeMailHelper(transaction, secrets);
                FAIL() << "Expected std::runtime_error for an empty password";
            }
            catch (const std::runtime_error& e) {
                const std::string what = e.what();
                EXPECT_THAT(what, testing::HasSubstr("mail_app_password"));
                EXPECT_THAT(what,
                    testing::HasSubstr("HONUWARE_MAIL_APP_PASSWORD"));
            }
        });
}

TEST(MailHelperTest, MakeMailHelperSucceedsWhenPasswordSeeded) {
    auto secrets = Secrets::Test::MakeTestSecretsHelper();
    secrets->AddSecretTest(Secrets::kMailAppPassword, "seeded-app-password");
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MakeMailHelperSucceedsWhenPasswordSeeded",
        [&](Transaction& transaction) {
            MailHelperPtr helper;
            EXPECT_NO_THROW(helper = MakeMailHelper(transaction, secrets));
            EXPECT_NE(helper, nullptr);
        });
}

// ---- The SMTP AUTH username (Deploying to AWS 4.7 — Amazon SES) ------------
//
// The helper always logged in as the SENDER ADDRESS, which is how Gmail works
// and how every deployment ran. Amazon SES issues an IAM-derived AKIA... SMTP
// username that is nothing like an address, so a deployment on SES needs a
// separate value. Asserted through the reader the transport uses
// (SmtpUsernameFor), built by the production MakeMailHelper from the secrets.

TEST(MailHelperTest, ResolveSmtpUsernameFallsBackToTheSenderAddress) {
    EXPECT_EQ(ResolveSmtpUsername("", "studio@example.com"), "studio@example.com");
}

TEST(MailHelperTest, ResolveSmtpUsernameUsesTheConfiguredValue) {
    EXPECT_EQ(
        ResolveSmtpUsername("AKIAEXAMPLESMTPUSER", "studio@example.com"),
        "AKIAEXAMPLESMTPUSER");
}

// The framework default is empty on purpose: empty is "log in as the sender",
// which is exactly what a database with no row for the key reads too
// (LookupSecret returns "" for a missing row). Both mean an existing Gmail
// deployment is unchanged by the key's arrival.
TEST(MailHelperTest, FrameworkDefaultsToLoggingInAsTheSender) {
    auto secrets = Secrets::Test::MakeTestSecretsHelper();
    EXPECT_EQ(secrets->LookupSecretTest(Secrets::kMailSmtpUsername), "");
}

TEST(MailHelperTest, MakeMailHelperLogsInAsTheSenderWhenNoUsernameIsConfigured) {
    auto secrets = Secrets::Test::MakeTestSecretsHelper();
    secrets->AddSecretTest(Secrets::kMailAppPassword, "seeded-app-password");
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MakeMailHelperLogsInAsTheSender",
        [&](Transaction& transaction) {
            MailHelperPtr helper = MakeMailHelper(transaction, secrets);
            EXPECT_EQ(
                helper->SmtpUsernameFor(MailAddress{ "Studio", "studio@example.com" }),
                "studio@example.com");
        });
}

TEST(MailHelperTest, MakeMailHelperLogsInAsTheConfiguredSmtpUsername) {
    auto secrets = Secrets::Test::MakeTestSecretsHelper();
    secrets->AddSecretTest(Secrets::kMailAppPassword, "seeded-app-password");
    secrets->AddSecretTest(Secrets::kMailSmtpUsername, "AKIAEXAMPLESMTPUSER");
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MakeMailHelperLogsInAsTheConfiguredUsername",
        [&](Transaction& transaction) {
            MailHelperPtr helper = MakeMailHelper(transaction, secrets);
            // The sender is still the studio's address — only the LOGIN name
            // changes. That split is the whole point: SES authenticates the
            // IAM user and the From address is a separately verified identity.
            EXPECT_EQ(
                helper->SmtpUsernameFor(MailAddress{ "Studio", "studio@example.com" }),
                "AKIAEXAMPLESMTPUSER");
        });
}

// The test double reports the historical answer, so a test that swaps it in
// sees the same username the real helper would have used before this key.
TEST(MailHelperTest, TestMailHelperReportsTheSenderAsTheUsername) {
    Mail::Test::TestMailHelperPtr mailHelper = Mail::Test::MakeTestMailHelper();
    EXPECT_EQ(
        mailHelper->SmtpUsernameFor(MailAddress{ "Studio", "studio@example.com" }),
        "studio@example.com");
}

TEST(MailHelperTest, SendMessageInvalidMethod) {
    MailAddress from{ "Knotty Yoga", "knottyyogaandspa@gmail.com" };
    MailAddress to{ "Mason Bendixen", "masonbendixen@hotmail.com" };
    MailMessage message(from, to);
    message.SetSubject("Test Subject");
    message.SetBodyText("This is a test email body.");
    message.SetBodyHtml("<h1>This is a test email body.</h1><p>The body!</p>");
    // Refused before a connection is opened, so no server is needed.
    MailHelperPtr mailHelper = MakeMailHelper(
        "127.0.0.1",
        1,
        "password",
        static_cast<MailAuthMethod>(-1));
    try {
        mailHelper->SendMail(message);
        FAIL() << "Expected std::invalid_argument";
    } catch(const std::invalid_argument& e) {
        EXPECT_STREQ("ConvertAuthMethod - Unsupported MailAuthMethod.", e.what());
    }
    catch (...) {
        FAIL() << "Expected std::invalid_argument";
    }
}

TEST(MailHelperTest, ParseMailAuthMethodBasic) {
    ASSERT_EQ(ParseMailAuthMethod("login"), MailAuthMethod::MAIL_AUTH_METHOD_LOGIN);
    ASSERT_EQ(ParseMailAuthMethod("tls"), MailAuthMethod::MAIL_AUTH_METHOD_TLS);
}

TEST(MailHelperTest, ParseMailAuthMethodInvalid) {
    try {
        ASSERT_EQ(ParseMailAuthMethod("invalid"), MailAuthMethod::MAIL_AUTH_METHOD_LOGIN);
        FAIL() << "Expected std::invalid_argument";
    }
    catch (const std::invalid_argument& e) {
        EXPECT_STREQ("ParseMailAuthMethod - Unsupported MailAuthMethod string.", e.what());
    }
    catch (...) {
        FAIL() << "Expected std::invalid_argument";
    }
}

TEST(MailHelperTest, TestMailHelperSend) {
    Mail::Test::TestMailHelperPtr testMailHelper = Mail::Test::MakeTestMailHelper();
    MailAddress from{ "Knotty Yoga", "knottyyogaandspa@gmail.com" };
    MailAddress to{ "Mason Bendixen", "masonbendixen@hotmail.com" };
    MailMessage message(from, to);
    message.SetSubject("Test Subject");
    message.SetBodyText("This is a test email body.");
    message.SetBodyHtml("<h1>This is a test email body.</h1><p>The body!</p>");
    MailMessage message2(message);
    message2.SetSubject("Test Subject 2");
    message2.SetBodyText("This is a second test email body.");
    message2.SetBodyHtml("<h1>This is a second test email body.</h1><p>The body!</p>");
    testMailHelper->SendMail(message);
    ASSERT_EQ(testMailHelper->GetMessages().size(), 1);
    ASSERT_TRUE(testMailHelper->GetMessages()[0] == message);
    ASSERT_EQ(testMailHelper->GetMessages()[0], message);
    testMailHelper->SendMail(message2);
    ASSERT_EQ(testMailHelper->GetMessages().size(), 2);
    ASSERT_EQ(testMailHelper->GetMessages()[0], message);
    ASSERT_EQ(testMailHelper->GetMessages()[1], message2);
}

TEST(MailHelperTest, SubjectIsOneLineOfPlainText) {
    MailMessage message(MailAddress{ "Sender", "sender@test.com" },
                        MailAddress{ "Recipient", "recipient@test.com" });
    message.SetSubject("<b>Pat</b> & co\r\nBcc: everyone@test.com\ninvited you");
    // Not escaped: a subject would show "&amp;" as those characters.
    EXPECT_EQ(message.GetSubject(),
              "<b>Pat</b> & coBcc: everyone@test.cominvited you");
}

TEST(MailHelperTest, AddAttachmentBasic) {
    MailAddress from{ "Sender", "sender@test.com" };
    MailAddress to{ "Recipient", "recipient@test.com" };
    MailMessage message(from, to);

    EXPECT_EQ(message.GetAttachments().size(), 0u);

    message.AddAttachment("booking.ics", "BEGIN:VCALENDAR\r\nEND:VCALENDAR\r\n", "calendar");

    ASSERT_EQ(message.GetAttachments().size(), 1u);
    EXPECT_EQ(message.GetAttachments()[0].filename, "booking.ics");
    EXPECT_EQ(message.GetAttachments()[0].content, "BEGIN:VCALENDAR\r\nEND:VCALENDAR\r\n");
    EXPECT_EQ(message.GetAttachments()[0].contentType, "calendar");
}

TEST(MailHelperTest, AddMultipleAttachments) {
    MailAddress from{ "Sender", "sender@test.com" };
    MailAddress to{ "Recipient", "recipient@test.com" };
    MailMessage message(from, to);

    message.AddAttachment("file1.ics", "content1", "calendar");
    message.AddAttachment("file2.txt", "content2", "plain");

    ASSERT_EQ(message.GetAttachments().size(), 2u);
    EXPECT_EQ(message.GetAttachments()[0].filename, "file1.ics");
    EXPECT_EQ(message.GetAttachments()[1].filename, "file2.txt");
    EXPECT_EQ(message.GetAttachments()[0].content, "content1");
    EXPECT_EQ(message.GetAttachments()[1].content, "content2");
}

TEST(MailHelperTest, CopyMessagePreservesAttachments) {
    MailAddress from{ "Sender", "sender@test.com" };
    MailAddress to{ "Recipient", "recipient@test.com" };
    MailMessage message(from, to);
    message.SetSubject("Test");
    message.AddAttachment("booking.ics", "ical-content", "calendar");

    MailMessage copy(message);

    ASSERT_EQ(copy.GetAttachments().size(), 1u);
    EXPECT_EQ(copy.GetAttachments()[0].filename, "booking.ics");
    EXPECT_EQ(copy.GetAttachments()[0].content, "ical-content");
}

TEST(MailHelperTest, MessageEqualityIncludesAttachments) {
    MailAddress from{ "Sender", "sender@test.com" };
    MailAddress to{ "Recipient", "recipient@test.com" };

    MailMessage msg1(from, to);
    msg1.SetSubject("Test");
    msg1.AddAttachment("booking.ics", "content", "calendar");

    MailMessage msg2(from, to);
    msg2.SetSubject("Test");
    msg2.AddAttachment("booking.ics", "content", "calendar");

    EXPECT_EQ(msg1, msg2);

    // Different attachment content should make them unequal
    MailMessage msg3(from, to);
    msg3.SetSubject("Test");
    msg3.AddAttachment("booking.ics", "different", "calendar");

    EXPECT_NE(msg1, msg3);
}

TEST(MailHelperTest, MessageEqualityNoAttachments) {
    MailAddress from{ "Sender", "sender@test.com" };
    MailAddress to{ "Recipient", "recipient@test.com" };

    MailMessage msg1(from, to);
    msg1.SetSubject("Test");

    MailMessage msg2(from, to);
    msg2.SetSubject("Test");

    EXPECT_EQ(msg1, msg2);

    // Adding attachment makes them unequal
    msg2.AddAttachment("file.ics", "data", "calendar");
    EXPECT_NE(msg1, msg2);
}

// ---- Added headers ----

MailMessage MakeTestMessage() {
    MailMessage message(MailAddress{"Studio", "studio@example.com"},
                        MailAddress{"Alice", "alice@example.com"});
    message.SetSubject("Hello");
    message.SetBodyText("First line\r\n.dotted\r\n");
    return message;
}

// The message's text with the time taken out: mailio writes the present one.
std::string TextWithoutDate(const MailMessage& message) {
    std::string text = MailMessageText(message);
    const std::size_t start = text.find("Date: ");
    if (start != std::string::npos) {
        text.replace(start, text.find("\r\n", start) - start, "Date: now");
    }
    return text;
}

TEST(MailHelperTest, AddHeaderKeepsTheOrder) {
    MailMessage message = MakeTestMessage();
    EXPECT_TRUE(message.GetHeaders().empty());
    message.AddHeader("X-B", "2");
    message.AddHeader("X-A", "1");
    EXPECT_EQ(message.GetHeaders(), (MailHeaderList{{"X-B", "2"}, {"X-A", "1"}}));
}

TEST(MailHelperTest, MessageEqualityIncludesHeaders) {
    MailMessage one = MakeTestMessage();
    MailMessage two = MakeTestMessage();
    one.AddHeader("X-A", "1");
    EXPECT_NE(one, two);
    two.AddHeader("X-A", "2");
    EXPECT_NE(one, two);
    MailMessage copy(one);
    EXPECT_EQ(one, copy);
}

TEST(MailHelperTest, AddHeaderRefusesWhatCouldBecomeSomethingElse) {
    MailMessage message = MakeTestMessage();
    message.AddHeader("List-Unsubscribe", "<https://studio.example/u>");
    const std::string text = TextWithoutDate(message);
    const std::string nul("a\0b", 3);
    const std::vector<std::pair<std::string, std::string>> refused = {
        // Empty.
        {"", "x"}, {"X-A", ""}, {"X-A", "   "},
        // Line breaks and other control characters, in the value and the name.
        {"X-A", "x\r\nBcc: victim@example.com"}, {"X-A", "x\nBcc: victim@example.com"},
        {"X-A", "x\rBcc: victim@example.com"}, {"X-A", "x\r\n\r\nbody"}, {"X-A", "x\n"},
        {"X-A", "\r\n x"}, {"X-A", nul}, {"X-A", "a\tb"}, {"X-A", "a\x7f"}, {"X-A", "a\x1b"},
        {"X-A\r\nBcc", "x"}, {"X-A\n", "x"}, {nul, "x"}, {"X\tA", "x"}, {"X\x7f", "x"},
        // Outside ASCII.
        {"X-A", "caf\xc3\xa9"}, {"X-Caf\xc3\xa9", "x"}, {"X-A", "\xff"},
        // Not a name.
        {"X-A:", "x"}, {"X:A", "x"}, {"X A", "x"}, {" X-A", "x"}, {"Bcc ", "x"},
        // Too long.
        {"X-A", std::string(901, 'a')}, {std::string(200, 'a'), std::string(800, 'a')},
        // Twice.
        {"List-Unsubscribe", "x"}, {"LIST-unsubscribe", "x"},
        // The helper's own.
        {"From", "x"}, {"Sender", "x"}, {"Reply-To", "x"}, {"To", "x"}, {"Cc", "x"},
        {"Bcc", "x"}, {"Subject", "x"}, {"Date", "x"}, {"Message-ID", "x"},
        {"MIME-Version", "x"}, {"Content-Type", "x"}, {"Content-Transfer-Encoding", "x"},
        {"content-anything", "x"}, {"bCC", "x"}, {"message-id", "x"}, {"mime-version", "x"},
    };
    for (const auto& [name, value] : refused) {
        EXPECT_THROW(message.AddHeader(name, value), std::invalid_argument)
            << name << " / " << value;
    }
    EXPECT_EQ(message.GetHeaders().size(), 1u);
    EXPECT_EQ(TextWithoutDate(message), text);
}

TEST(MailHelperTest, BothUnsubscribeHeadersAreInTheText) {
    MailMessage message = MakeTestMessage();
    const std::string plain = TextWithoutDate(message);
    message.AddHeader("List-Unsubscribe", "<https://studio.example/u?t=1>");
    message.AddHeader("List-Unsubscribe-Post", "List-Unsubscribe=One-Click");
    // In front of the text there would have been, which is untouched.
    EXPECT_EQ(TextWithoutDate(message),
              "List-Unsubscribe: <https://studio.example/u?t=1>\r\n"
              "List-Unsubscribe-Post: List-Unsubscribe=One-Click\r\n" + plain);
}

TEST(MailHelperTest, ALongHeaderValueIsOnOneLine) {
    for (const std::size_t length : {300u, 900u}) {
        MailMessage message = MakeTestMessage();
        const std::string start = "<https://studio.example/u?t=";
        const std::string value = start + std::string(length - start.size() - 1, 'a') + ">";
        ASSERT_EQ(value.size(), length);
        message.AddHeader("List-Unsubscribe", value);
        EXPECT_THAT(MailMessageText(message),
                    testing::StartsWith("List-Unsubscribe: " + value + "\r\n"));
    }
}

TEST(MailHelperTest, AHeaderNamedWithADotArrivesWhole) {
    // SMTP takes the first dot off any line that starts with one.
    MailMessage message = MakeTestMessage();
    message.AddHeader(".x", "1");
    EXPECT_THAT(MailMessageText(message), testing::StartsWith("..x: 1\r\n"));
}

// ---- The text of an email with no added header ----

TEST(MailHelperTest, PlainTextEmailText) {
    EXPECT_EQ(TextWithoutDate(MakeTestMessage()),
              "From: Studio <studio@example.com>\r\n"
              "To: Alice <alice@example.com>\r\n"
              "Date: now\r\n"
              "Content-Type: text/plain; charset=utf-8\r\n"
              "Subject: Hello\r\n"
              "\r\n"
              "First line\r\n"
              "..dotted\r\n");
}

TEST(MailHelperTest, HtmlEmailText) {
    MailMessage message = MakeTestMessage();
    message.SetBodyHtml("<h1>Hi</h1>\r\n<p>There</p>");
    EXPECT_EQ(TextWithoutDate(message),
              "From: Studio <studio@example.com>\r\n"
              "To: Alice <alice@example.com>\r\n"
              "Date: now\r\n"
              "Content-Type: text/html; charset=utf-8\r\n"
              "Subject: Hello\r\n"
              "\r\n"
              "<h1>Hi</h1>\r\n"
              "<p>There</p>\r\n");
}

TEST(MailHelperTest, AttachmentEmailText) {
    MailMessage message = MakeTestMessage();
    message.AddAttachment("booking.ics", "BEGIN:VCALENDAR", "calendar");
    const std::string text = TextWithoutDate(message);
    EXPECT_THAT(text, testing::HasSubstr("MIME-Version: 1.0\r\n"));
    EXPECT_THAT(text, testing::HasSubstr("Content-Type: multipart/mixed"));
    EXPECT_THAT(text, testing::HasSubstr("booking.ics"));
    EXPECT_THAT(text, testing::HasSubstr("QkVHSU46VkNBTEVOREFS"));  // the content, in base64
    // smtp_session_test.cpp holds all of it against what mailio alone sends.
}

TEST(MailHelperTest, TestMailHelperCapturesAttachments) {
    Mail::Test::TestMailHelperPtr testMailHelper = Mail::Test::MakeTestMailHelper();
    MailAddress from{ "Sender", "sender@test.com" };
    MailAddress to{ "Recipient", "recipient@test.com" };
    MailMessage message(from, to);
    message.SetSubject("Booking Confirmed");
    message.SetBodyHtml("<p>Your booking</p>");
    message.AddAttachment("booking.ics", "BEGIN:VCALENDAR\r\nEND:VCALENDAR\r\n", "calendar");

    testMailHelper->SendMail(message);

    ASSERT_EQ(testMailHelper->GetMessages().size(), 1u);
    const auto& sent = testMailHelper->GetMessages()[0];
    ASSERT_EQ(sent.GetAttachments().size(), 1u);
    EXPECT_EQ(sent.GetAttachments()[0].filename, "booking.ics");
    EXPECT_EQ(sent.GetAttachments()[0].content, "BEGIN:VCALENDAR\r\nEND:VCALENDAR\r\n");
    EXPECT_EQ(sent.GetAttachments()[0].contentType, "calendar");
    EXPECT_EQ(sent, message);
}

// ---- addresses that can't receive mail ----

TEST(MailHelperTest, IsUndeliverableAddressIsAnyInvalidDomain) {
    EXPECT_TRUE(IsUndeliverableAddress("no-sign-in-5@no-sign-in.invalid"));
    EXPECT_TRUE(IsUndeliverableAddress("merged-5@merged.invalid"));
    EXPECT_TRUE(IsUndeliverableAddress(" Merged-5@Merged.INVALID "));
    EXPECT_TRUE(IsUndeliverableAddress("a@merged.invalid."));
    EXPECT_TRUE(IsUndeliverableAddress("a@invalid"));

    EXPECT_FALSE(IsUndeliverableAddress("kit@example.com"));
    EXPECT_FALSE(IsUndeliverableAddress("kit@notinvalid"));
    EXPECT_FALSE(IsUndeliverableAddress("kit@merged.invalid.example.com"));
    EXPECT_FALSE(IsUndeliverableAddress("kit.invalid@example.com"));
    EXPECT_FALSE(IsUndeliverableAddress("merged.invalid"));
    EXPECT_FALSE(IsUndeliverableAddress(""));
}

TEST(MailHelperTest, WithRecipientsKeepsEverythingButTheRecipients) {
    MailMessage message(
        MailAddress{ "Studio", "studio@example.com" }, MailAddress{ "Kit", "kit@example.com" });
    message.SetSubject("Subject");
    message.SetBodyText("Text");
    message.SetBodyHtml("<p>Html</p>");
    message.AddAttachment("booking.ics", "content", "calendar");

    const MailMessage readdressed =
        message.WithRecipients({ MailAddress{ "Lee", "lee@example.com" } });

    MailMessage expected(
        MailAddress{ "Studio", "studio@example.com" }, MailAddress{ "Lee", "lee@example.com" });
    expected.SetSubject("Subject");
    expected.SetBodyText("Text");
    expected.SetBodyHtml("<p>Html</p>");
    expected.AddAttachment("booking.ics", "content", "calendar");
    EXPECT_EQ(readdressed, expected);
    EXPECT_EQ(message.GetTo()[0].address, "kit@example.com");
}

TEST(MailHelperTest, AnUndeliverableRecipientIsLeftOutOfTheMessage) {
    Mail::Test::TestMailHelperPtr inner = Mail::Test::MakeTestMailHelper();
    MailHelperPtr helper = WithoutUndeliverableRecipients(inner);
    const MailAddress good{ "Kit", "kit@example.com" };
    MailMessage message(
        MailAddress{ "Studio", "studio@example.com" },
        MailAddressList{ MailAddress{ "Ava", "no-sign-in-5@no-sign-in.invalid" }, good });
    message.SetSubject("Hello");
    message.AddAttachment("booking.ics", "content", "calendar");

    helper->SendMail(message);

    ASSERT_EQ(inner->GetMessages().size(), 1u);
    EXPECT_EQ(inner->GetMessages()[0], message.WithRecipients({ good }));
}

TEST(MailHelperTest, AMessageWithOnlyUndeliverableRecipientsIsNotSent) {
    Mail::Test::TestMailHelperPtr inner = Mail::Test::MakeTestMailHelper();
    MailHelperPtr helper = WithoutUndeliverableRecipients(inner);

    helper->SendMail(MailMessage(
        MailAddress{ "Studio", "studio@example.com" },
        MailAddressList{ MailAddress{ "Ava", "no-sign-in-5@no-sign-in.invalid" },
                         MailAddress{ "Old", "merged-6@merged.invalid" } }));

    EXPECT_TRUE(inner->GetMessages().empty());
}

TEST(MailHelperTest, AMessageToGoodAddressesPassesThroughUnchanged) {
    Mail::Test::TestMailHelperPtr inner = Mail::Test::MakeTestMailHelper();
    MailHelperPtr helper = WithoutUndeliverableRecipients(inner);
    const MailMessage message(
        MailAddress{ "Studio", "studio@example.com" },
        MailAddressList{ MailAddress{ "Kit", "kit@example.com" },
                         MailAddress{ "Lee", "lee@example.com" } });

    helper->SendMail(message);

    ASSERT_EQ(inner->GetMessages().size(), 1u);
    EXPECT_EQ(inner->GetMessages()[0], message);
    EXPECT_EQ(WithoutUndeliverableRecipients(nullptr), nullptr);
}

// Nothing listens on port 1, so any send that got as far as the real transport
// would throw.
TEST(MailHelperTest, EveryMakeMailHelperLeavesUndeliverableRecipientsOut) {
    const MailAddress from{ "Studio", "studio@example.com" };
    const MailMessage undeliverable(from, MailAddress{ "Old", "merged-6@merged.invalid" });
    const MailAuthMethod login = MailAuthMethod::MAIL_AUTH_METHOD_LOGIN;

    EXPECT_NO_THROW(
        MakeMailHelper("127.0.0.1", 1, "password", login)->SendMail(undeliverable));
    EXPECT_NO_THROW(
        MakeMailHelper("127.0.0.1", 1, "user", "password", login)->SendMail(undeliverable));

    auto secrets = Secrets::Test::MakeTestSecretsHelper();
    secrets->AddSecretTest(Secrets::kMailAppPassword, "seeded-app-password");
    secrets->AddSecretTest(Secrets::kMailServerName, "127.0.0.1");
    secrets->AddSecretTest(Secrets::kMailServerPort, "1");
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MakeMailHelperLeavesUndeliverableOut",
        [&](Transaction& transaction) {
            MailHelperPtr helper = MakeMailHelper(transaction, secrets);
            EXPECT_NO_THROW(helper->SendMail(undeliverable));
            EXPECT_ANY_THROW(helper->SendMail(
                MailMessage(from, MailAddress{ "Kit", "kit@example.com" })));
        });
}

} // namespace {
} // namespace Mail
