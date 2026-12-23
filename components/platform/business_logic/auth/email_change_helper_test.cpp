#include "email_change_helper.h"

#include <regex>
#include <string>

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include "business_logic/auth/auth_helper.h"
#include "business_logic/auth/person.h"
#include "business_logic/auth/login_gate.h"
#include "db_schema/email_verifications.h"
#include "db_schema/login_attempts.h"
#include "db_schema/people.h"
#include "sql_util/table_helpers/email_verifications.h"
#include "sql_util/table_helpers/login_attempts.h"
#include "sql_util/table_helpers/people.h"
#include "test/src/util/database_test_helper.h"
#include "util/mail/mail_helper_test_util.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"
#include "util/thread_pool.h"

// Security finding S3. Every outcome is read back through the code that uses
// it in production: PersonHelper::LookupPerson / IsPerson for the address and
// whether it is verified, PersonHelper::VerifyPassword for the password, and
// ConfirmChange itself for whether a link still works.

namespace Auth {
namespace {

using ::Mail::Test::MakeTestMailHelper;
using ::Mail::Test::TestMailHelperPtr;
using ::testing::HasSubstr;
using RequestOutcome = EmailChangeRequestOutcome;
using ConfirmOutcome = EmailChangeConfirmOutcome;

constexpr std::string_view kPassword = "current-password";
constexpr std::string_view kOldEmail = "alice@example.com";
constexpr std::string_view kNewEmail = "alice.new@example.org";

// Explicit branding, so the framework-only build (no app defaults) and the app
// build (Knotty Yoga's) read the same values.
Secrets::Test::SecretsHelperTestPtr MakeSecrets() {
    auto secrets = Secrets::Test::MakeTestSecretsHelper();
    secrets->AddSecretTest(Secrets::kMailSenderName, "Test Studio");
    secrets->AddSecretTest(Secrets::kMailSenderAddress, "studio@example.com");
    secrets->AddSecretTest(Secrets::kWebsiteAddressLogin, "https://example.com/");
    return secrets;
}

int64_t AddVerifiedPerson(
    Transaction& tx, TestDatabaseUtil& testDb, std::string_view email) {
    PersonHelper personHelper(testDb.GetDatabaseHelper());
    personHelper.CreateFullyValidatedUser(
        tx, PersonInfo{ std::string(email), "Alice", "Smith" }, kPassword);
    TableHelpers::People people(testDb.GetDatabaseHelper());
    return std::stoll(people.LookupPersonByEmail(tx, email)
                          .at(std::string(DbSchema::kPeopleId)));
}

std::string EmailOf(Transaction& tx, TestDatabaseUtil& testDb, int64_t personId) {
    PersonHelper personHelper(testDb.GetDatabaseHelper());
    PersonInfo info;
    EXPECT_TRUE(personHelper.LookupPerson(tx, personId, info)) << "still a verified account";
    return info.email;
}

std::string SecretIn(const ::Mail::MailMessage& message) {
    std::smatch match;
    const std::string body = message.GetBodyHtml();
    EXPECT_TRUE(std::regex_search(body, match, std::regex("secret=([A-Za-z0-9_-]+)")));
    return match.size() > 1 ? match[1].str() : std::string();
}

// Asks for the change, flushes the queued send, and returns the secret from
// the link in the one mail it produced.
std::string RequestAndReadSecret(
    Transaction& tx, TestDatabaseUtil& testDb, Secrets::SecretsHelperPtr secrets,
    int64_t personId, std::string_view newEmail = kNewEmail) {
    TestMailHelperPtr mail = MakeTestMailHelper();
    EmailChangeHelper helper(testDb.GetDatabaseHelper());
    EXPECT_EQ(helper.RequestChange(tx, secrets, mail, personId, kPassword, newEmail),
              RequestOutcome::Mailed);
    ThreadPool::GetInstance().Shutdown();
    EXPECT_EQ(mail->GetMessages().size(), 1u);
    if (mail->GetMessages().empty()) {
        return {};
    }
    return SecretIn(mail->GetMessages()[0]);
}

EmailChangeConfirmResult Confirm(
    Transaction& tx, TestDatabaseUtil& testDb, Secrets::SecretsHelperPtr secrets,
    std::string_view secret, std::string_view newEmail = kNewEmail,
    std::string_view email = kOldEmail, ::Mail::MailHelperPtr mail = nullptr) {
    EmailChangeHelper helper(testDb.GetDatabaseHelper());
    EmailChangeConfirmResult result =
        helper.ConfirmChange(tx, secrets, mail, email, newEmail, secret);
    ThreadPool::GetInstance().Shutdown();
    return result;
}

TEST(EmailChangeHelperTest, ARequestMailsTheNewAddressAndLeavesTheAccountsEmailAlone) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EmailChangeRequestMails", [&](Transaction& tx) {
        auto secrets = MakeSecrets();
        const int64_t personId = AddVerifiedPerson(tx, testDb, kOldEmail);
        TestMailHelperPtr mail = MakeTestMailHelper();
        EmailChangeHelper helper(testDb.GetDatabaseHelper());

        EXPECT_EQ(helper.RequestChange(tx, secrets, mail, personId, kPassword, "Alice.New@Example.org"),
                  RequestOutcome::Mailed);
        ThreadPool::GetInstance().Shutdown();

        ASSERT_EQ(mail->GetMessages().size(), 1u);
        const ::Mail::MailMessage& message = mail->GetMessages()[0];
        EXPECT_EQ(message.GetTo()[0].address, std::string(kNewEmail));
        EXPECT_EQ(message.GetSubject(), "Confirm your new Test Studio email address");
        EXPECT_THAT(message.GetBodyHtml(), HasSubstr(
            "https://example.com/confirm-email-change?email=alice%40example.com"
            "&amp;new_email=alice.new%40example.org&amp;secret="));
        EXPECT_EQ(EmailOf(tx, testDb, personId), std::string(kOldEmail));
        EXPECT_FALSE(PersonHelper(testDb.GetDatabaseHelper()).IsPerson(tx, kNewEmail));
    });
}

TEST(EmailChangeHelperTest, ARequestNeedsTheRightCurrentPassword) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EmailChangeRequestPassword", [&](Transaction& tx) {
        auto secrets = MakeSecrets();
        const int64_t personId = AddVerifiedPerson(tx, testDb, kOldEmail);
        TestMailHelperPtr mail = MakeTestMailHelper();
        EmailChangeHelper helper(testDb.GetDatabaseHelper());

        EXPECT_EQ(helper.RequestChange(tx, secrets, mail, personId, "wrong-password", kNewEmail),
                  RequestOutcome::WrongPassword);
        EXPECT_EQ(helper.RequestChange(tx, secrets, mail, personId, "", kNewEmail),
                  RequestOutcome::WrongPassword);
        ThreadPool::GetInstance().Shutdown();

        EXPECT_TRUE(mail->GetMessages().empty());
        TableHelpers::EmailVerifications rows(testDb.GetDatabaseHelper(), nullptr);
        EXPECT_TRUE(rows.LockLiveForPerson(tx, personId).empty()) << "no link was stored";
        EXPECT_EQ(EmailOf(tx, testDb, personId), std::string(kOldEmail));
    });
}

TEST(EmailChangeHelperTest, TheAccountsOwnAddressInAnyCaseIsUnchangedAndAsksForNoPassword) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EmailChangeUnchanged", [&](Transaction& tx) {
        auto secrets = MakeSecrets();
        const int64_t personId = AddVerifiedPerson(tx, testDb, kOldEmail);
        TestMailHelperPtr mail = MakeTestMailHelper();
        EmailChangeHelper helper(testDb.GetDatabaseHelper());

        EXPECT_EQ(helper.RequestChange(tx, secrets, mail, personId, "", " ALICE@example.com "),
                  RequestOutcome::Unchanged);
        ThreadPool::GetInstance().Shutdown();
        EXPECT_TRUE(mail->GetMessages().empty());
    });
}

TEST(EmailChangeHelperTest, AnAddressAnotherAccountHasIsRefused) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EmailChangeTaken", [&](Transaction& tx) {
        auto secrets = MakeSecrets();
        const int64_t personId = AddVerifiedPerson(tx, testDb, kOldEmail);
        AddVerifiedPerson(tx, testDb, "bob@example.com");
        TestMailHelperPtr mail = MakeTestMailHelper();
        EmailChangeHelper helper(testDb.GetDatabaseHelper());

        EXPECT_EQ(helper.RequestChange(tx, secrets, mail, personId, kPassword, "Bob@example.com"),
                  RequestOutcome::AddressTaken);
        ThreadPool::GetInstance().Shutdown();
        EXPECT_TRUE(mail->GetMessages().empty());
    });
}

TEST(EmailChangeHelperTest, AnUnusableAddressIsRefused) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EmailChangeUnusable", [&](Transaction& tx) {
        auto secrets = MakeSecrets();
        const int64_t personId = AddVerifiedPerson(tx, testDb, kOldEmail);
        TestMailHelperPtr mail = MakeTestMailHelper();
        EmailChangeHelper helper(testDb.GetDatabaseHelper());

        for (const char* address : { "", "no-at-sign", "<b>x</b>@example.com", "a@b" }) {
            EXPECT_EQ(helper.RequestChange(tx, secrets, mail, personId, kPassword, address),
                      RequestOutcome::InvalidAddress) << address;
        }
        ThreadPool::GetInstance().Shutdown();
        EXPECT_TRUE(mail->GetMessages().empty());
    });
}

TEST(EmailChangeHelperTest, AnAccountWithNoPasswordIsRefused) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EmailChangeNoPassword", [&](Transaction& tx) {
        auto secrets = MakeSecrets();
        const int64_t personId = AddVerifiedPerson(tx, testDb, kOldEmail);
        // As a Google sign-in leaves a new account.
        TableHelpers::People(testDb.GetDatabaseHelper()).UpdatePassword(tx, personId, "");
        TestMailHelperPtr mail = MakeTestMailHelper();
        EmailChangeHelper helper(testDb.GetDatabaseHelper());

        EXPECT_EQ(helper.RequestChange(tx, secrets, mail, personId, "", kNewEmail),
                  RequestOutcome::NoPassword);
        ThreadPool::GetInstance().Shutdown();
        EXPECT_TRUE(mail->GetMessages().empty());
    });
}

constexpr int64_t kHourUs = 3600LL * 1000000LL;

TEST(EmailChangeHelperTest, AWrongPasswordIsAFailedSignInAndAMissingOneIsNot) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EmailChangeCountsGuesses", [&](Transaction& tx) {
        auto secrets = MakeSecrets();
        const int64_t personId = AddVerifiedPerson(tx, testDb, kOldEmail);
        EmailChangeHelper helper(testDb.GetDatabaseHelper());
        TableHelpers::LoginAttempts attempts(testDb.GetDatabaseHelper());

        EXPECT_EQ(helper.RequestChange(tx, secrets, nullptr, personId, "", kNewEmail, "10.0.0.1"),
                  RequestOutcome::WrongPassword);
        EXPECT_EQ(attempts.RecentAttemptCountForEmail(
                      tx, kOldEmail, DbSchema::kLoginAttemptsKindLogin, kHourUs), 0);

        EXPECT_EQ(helper.RequestChange(tx, secrets, nullptr, personId, "guess", kNewEmail, "10.0.0.1"),
                  RequestOutcome::WrongPassword);
        EXPECT_EQ(attempts.RecentFailureCountForEmail(
                      tx, kOldEmail, DbSchema::kLoginAttemptsKindLogin, kHourUs), 1);
        EXPECT_EQ(attempts.RecentFailureCountForIp(
                      tx, "10.0.0.1", DbSchema::kLoginAttemptsKindLogin, kHourUs), 1);
    });
}

TEST(EmailChangeHelperTest, WrongPasswordsLockTheAccountAsAtSignIn) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EmailChangeLocks", [&](Transaction& tx) {
        auto secrets = MakeSecrets();
        secrets->AddSecretTest(Secrets::kAuthAccountLockoutAfterFailures, "2");
        const int64_t personId = AddVerifiedPerson(tx, testDb, kOldEmail);
        EmailChangeHelper helper(testDb.GetDatabaseHelper());

        EXPECT_EQ(helper.RequestChange(tx, secrets, nullptr, personId, "guess", kNewEmail),
                  RequestOutcome::WrongPassword);
        EXPECT_EQ(helper.RequestChange(tx, secrets, nullptr, personId, "guess", kNewEmail),
                  RequestOutcome::WrongPasswordLockedAccount);
        EXPECT_EQ(helper.RequestChange(tx, secrets, nullptr, personId, kPassword, kNewEmail),
                  RequestOutcome::TooManyPasswordAttempts);
        EXPECT_EQ(LoginGate(testDb.GetDatabaseHelper()).CheckBeforeLogin(
                      tx, secrets, kOldEmail, ""),
                  LoginGateResult::AccountLocked);
        // The account's own address is still no change, and not limited.
        EXPECT_EQ(helper.RequestChange(tx, secrets, nullptr, personId, "", kOldEmail),
                  RequestOutcome::Unchanged);
    });
}

TEST(EmailChangeHelperTest, AnAddressOverTheSignInLimitIsRefusedWhateverTheAccount) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EmailChangeIpLimit", [&](Transaction& tx) {
        auto secrets = MakeSecrets();
        secrets->AddSecretTest(Secrets::kAuthLoginMaxFailuresPerIpPerWindow, "1");
        const int64_t aliceId = AddVerifiedPerson(tx, testDb, kOldEmail);
        const int64_t bobId = AddVerifiedPerson(tx, testDb, "bob@example.com");
        EmailChangeHelper helper(testDb.GetDatabaseHelper());

        EXPECT_EQ(helper.RequestChange(tx, secrets, nullptr, aliceId, "guess", kNewEmail, "10.0.0.1"),
                  RequestOutcome::WrongPassword);
        EXPECT_EQ(helper.RequestChange(tx, secrets, nullptr, bobId, kPassword, kNewEmail, "10.0.0.1"),
                  RequestOutcome::TooManyPasswordAttempts);
        EXPECT_EQ(helper.RequestChange(tx, secrets, nullptr, bobId, kPassword, kNewEmail, "10.0.0.2"),
                  RequestOutcome::Mailed);
    });
}

TEST(EmailChangeHelperTest, TheRightPasswordClearsTheLockCountAsAtSignIn) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EmailChangeClearsLockCount", [&](Transaction& tx) {
        auto secrets = MakeSecrets();
        const int64_t personId = AddVerifiedPerson(tx, testDb, kOldEmail);
        EmailChangeHelper helper(testDb.GetDatabaseHelper());
        auto failedCount = [&]() {
            return tx.RunSqlStatementReturningOneValue(
                "SELECT failed_login_attempts FROM people WHERE id = $1",
                std::to_string(personId));
        };

        EXPECT_EQ(helper.RequestChange(tx, secrets, nullptr, personId, "guess", kNewEmail),
                  RequestOutcome::WrongPassword);
        EXPECT_EQ(failedCount(), "1");
        EXPECT_EQ(helper.RequestChange(tx, secrets, nullptr, personId, kPassword, kNewEmail),
                  RequestOutcome::Mailed);
        EXPECT_EQ(failedCount(), "0");
    });
}

TEST(EmailChangeHelperTest, OnlyRequestsThatMailCountTowardsTheMailCaps) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EmailChangeMailCount", [&](Transaction& tx) {
        auto secrets = MakeSecrets();
        secrets->AddSecretTest(Secrets::kAuthEmailChangeMaxMailsPerAccountPerWindow, "1");
        const int64_t personId = AddVerifiedPerson(tx, testDb, kOldEmail);
        AddVerifiedPerson(tx, testDb, "bob@example.com");
        TestMailHelperPtr mail = MakeTestMailHelper();
        EmailChangeHelper helper(testDb.GetDatabaseHelper());

        EXPECT_EQ(helper.RequestChange(tx, secrets, mail, personId, "guess", kNewEmail),
                  RequestOutcome::WrongPassword);
        EXPECT_EQ(helper.RequestChange(tx, secrets, mail, personId, kPassword, "bob@example.com"),
                  RequestOutcome::AddressTaken);
        EXPECT_EQ(helper.RequestChange(tx, secrets, mail, personId, kPassword, "nonsense"),
                  RequestOutcome::InvalidAddress);
        EXPECT_EQ(helper.RequestChange(tx, secrets, mail, personId, kPassword, kNewEmail),
                  RequestOutcome::Mailed);
        EXPECT_EQ(helper.RequestChange(tx, secrets, mail, personId, kPassword, "other@example.org"),
                  RequestOutcome::TooManyMails);
        ThreadPool::GetInstance().Shutdown();
        EXPECT_EQ(mail->GetMessages().size(), 1u);
        EXPECT_EQ(helper.GetPendingEmail(tx, personId), std::string(kNewEmail))
            << "the refused request leaves the first link good";
    });
}

TEST(EmailChangeHelperTest, AConfirmedChangeDoesNotStartTheAccountsMailCountAgain) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EmailChangeCountSurvives", [&](Transaction& tx) {
        auto secrets = MakeSecrets();
        secrets->AddSecretTest(Secrets::kAuthEmailChangeMaxMailsPerAccountPerWindow, "1");
        const int64_t personId = AddVerifiedPerson(tx, testDb, kOldEmail);
        const std::string secret = RequestAndReadSecret(tx, testDb, secrets, personId);
        ASSERT_EQ(Confirm(tx, testDb, secrets, secret).outcome, ConfirmOutcome::Changed);

        EmailChangeHelper helper(testDb.GetDatabaseHelper());
        EXPECT_EQ(helper.RequestChange(
                      tx, secrets, nullptr, personId, kPassword, "victim@example.org"),
                  RequestOutcome::TooManyMails);
    });
}

TEST(EmailChangeHelperTest, AnUnverifiedAccountCanNotAsk) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EmailChangeUnverified", [&](Transaction& tx) {
        auto secrets = MakeSecrets();
        TableHelpers::People people(testDb.GetDatabaseHelper());
        const int64_t personId = people.AddPerson(tx, kOldEmail, "Alice", "Smith", "hash");
        EmailChangeHelper helper(testDb.GetDatabaseHelper());

        EXPECT_THROW(helper.RequestChange(tx, secrets, nullptr, personId, kPassword, kNewEmail),
                     std::invalid_argument);
    });
}

TEST(EmailChangeHelperTest, FollowingTheLinkChangesTheEmailKeepsItVerifiedAndTellsTheOldAddress) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EmailChangeConfirm", [&](Transaction& tx) {
        auto secrets = MakeSecrets();
        const int64_t personId = AddVerifiedPerson(tx, testDb, kOldEmail);
        const std::string secret = RequestAndReadSecret(tx, testDb, secrets, personId);
        TestMailHelperPtr mail = MakeTestMailHelper();

        EmailChangeConfirmResult result =
            Confirm(tx, testDb, secrets, secret, kNewEmail, kOldEmail, mail);

        EXPECT_EQ(result.outcome, ConfirmOutcome::Changed);
        EXPECT_EQ(result.personId, personId);
        EXPECT_EQ(result.oldEmail, std::string(kOldEmail));
        EXPECT_EQ(result.newEmail, std::string(kNewEmail));
        EXPECT_EQ(EmailOf(tx, testDb, personId), std::string(kNewEmail));
        PersonHelper personHelper(testDb.GetDatabaseHelper());
        EXPECT_TRUE(personHelper.VerifyPassword(tx, kNewEmail, kPassword));
        EXPECT_FALSE(personHelper.IsPerson(tx, kOldEmail));

        ASSERT_EQ(mail->GetMessages().size(), 1u);
        const ::Mail::MailMessage& notice = mail->GetMessages()[0];
        EXPECT_EQ(notice.GetTo()[0].address, std::string(kOldEmail));
        EXPECT_EQ(notice.GetSubject(), "Your Test Studio email address was changed");
        EXPECT_THAT(notice.GetBodyHtml(), HasSubstr(
            "changed from alice@example.com to alice.new@example.org"));

        // The link works once.
        EXPECT_EQ(Confirm(tx, testDb, secrets, secret, kNewEmail, kNewEmail).outcome,
                  ConfirmOutcome::InvalidLink);
    });
}

// Review finding 2: the server keeps the address a change waits on, and
// forgets it once the change is made.
TEST(EmailChangeHelperTest, ThePendingAddressIsKeptUntilTheLinkIsFollowed) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EmailChangePendingAddress", [&](Transaction& tx) {
        auto secrets = MakeSecrets();
        const int64_t personId = AddVerifiedPerson(tx, testDb, kOldEmail);
        EmailChangeHelper helper(testDb.GetDatabaseHelper());
        EXPECT_EQ(helper.GetPendingEmail(tx, personId), "");

        const std::string secret =
            RequestAndReadSecret(tx, testDb, secrets, personId, " Alice.New@Example.org");
        EXPECT_EQ(helper.GetPendingEmail(tx, personId), std::string(kNewEmail));

        EXPECT_EQ(Confirm(tx, testDb, secrets, secret).outcome, ConfirmOutcome::Changed);
        EXPECT_EQ(helper.GetPendingEmail(tx, personId), "");
    });
}

TEST(EmailChangeHelperTest, ALinkCanNotBePointedAtAnotherAddress) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EmailChangeOtherAddress", [&](Transaction& tx) {
        auto secrets = MakeSecrets();
        const int64_t personId = AddVerifiedPerson(tx, testDb, kOldEmail);
        const std::string secret = RequestAndReadSecret(tx, testDb, secrets, personId);

        EXPECT_EQ(Confirm(tx, testDb, secrets, secret, "mallory@example.net").outcome,
                  ConfirmOutcome::InvalidLink);
        EXPECT_EQ(EmailOf(tx, testDb, personId), std::string(kOldEmail));
        // The right address still works: that was one wrong try.
        EXPECT_EQ(Confirm(tx, testDb, secrets, secret).outcome, ConfirmOutcome::Changed);
    });
}

// Review finding 1: the confirmation endpoint is public, so a stranger who
// knows only the member's address can post as many wrong links as they like.
// None of them may spend the member's real one.
TEST(EmailChangeHelperTest, WrongLinksFromAStrangerDoNotSpendTheMembersLink) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EmailChangeStranger", [&](Transaction& tx) {
        auto secrets = MakeSecrets();
        const int64_t personId = AddVerifiedPerson(tx, testDb, kOldEmail);
        const std::string secret = RequestAndReadSecret(tx, testDb, secrets, personId);

        for (int i = 0; i < 20; ++i) {
            EXPECT_EQ(Confirm(tx, testDb, secrets, "AAAA", "mallory@example.net").outcome,
                      ConfirmOutcome::InvalidLink);
            EXPECT_EQ(Confirm(tx, testDb, secrets,
                              "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA").outcome,
                      ConfirmOutcome::InvalidLink);
        }
        EXPECT_EQ(EmailOf(tx, testDb, personId), std::string(kOldEmail));
        EXPECT_EQ(Confirm(tx, testDb, secrets, secret).outcome, ConfirmOutcome::Changed);
        EXPECT_EQ(EmailOf(tx, testDb, personId), std::string(kNewEmail));
    });
}

TEST(EmailChangeHelperTest, AnExpiredLinkDoesNothing) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EmailChangeExpired", [&](Transaction& tx) {
        auto secrets = MakeSecrets();
        const int64_t personId = AddVerifiedPerson(tx, testDb, kOldEmail);
        const std::string secret = RequestAndReadSecret(tx, testDb, secrets, personId);
        tx.RunSqlStatement(
            "UPDATE email_verifications SET expires_at = now_us() - 1 WHERE person_id = $1",
            std::to_string(personId));

        EXPECT_EQ(Confirm(tx, testDb, secrets, secret).outcome, ConfirmOutcome::InvalidLink);
        EXPECT_EQ(EmailOf(tx, testDb, personId), std::string(kOldEmail));
    });
}

TEST(EmailChangeHelperTest, ASecondRequestReplacesTheFirstLink) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EmailChangeReplace", [&](Transaction& tx) {
        auto secrets = MakeSecrets();
        const int64_t personId = AddVerifiedPerson(tx, testDb, kOldEmail);
        const std::string first = RequestAndReadSecret(tx, testDb, secrets, personId);
        const std::string second =
            RequestAndReadSecret(tx, testDb, secrets, personId, "alice.other@example.org");

        EXPECT_EQ(Confirm(tx, testDb, secrets, first).outcome, ConfirmOutcome::InvalidLink);
        EXPECT_EQ(Confirm(tx, testDb, secrets, second, "alice.other@example.org").outcome,
                  ConfirmOutcome::Changed);
        EXPECT_EQ(EmailOf(tx, testDb, personId), "alice.other@example.org");
    });
}

TEST(EmailChangeHelperTest, AnAddressTakenBeforeTheLinkIsFollowedIsNotTaken) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EmailChangeTakenMeanwhile", [&](Transaction& tx) {
        auto secrets = MakeSecrets();
        const int64_t personId = AddVerifiedPerson(tx, testDb, kOldEmail);
        const std::string secret = RequestAndReadSecret(tx, testDb, secrets, personId);
        // The address's owner signs up (or in with Google) meanwhile.
        AddVerifiedPerson(tx, testDb, kNewEmail);

        EXPECT_EQ(Confirm(tx, testDb, secrets, secret).outcome, ConfirmOutcome::AddressTaken);
        EXPECT_EQ(EmailOf(tx, testDb, personId), std::string(kOldEmail));
    });
}

TEST(EmailChangeHelperTest, TheLinksHashBindsTheNewAddress) {
    AuthHelper auth;
    const std::string secret = auth.Base64Encode(auth.RandomBytes(32));
    EXPECT_FALSE(EmailChangeHelper::HashLink(secret, "a@example.com").empty());
    EXPECT_EQ(EmailChangeHelper::HashLink(secret, "a@example.com"),
              EmailChangeHelper::HashLink(secret, " A@Example.com"));
    EXPECT_NE(EmailChangeHelper::HashLink(secret, "a@example.com"),
              EmailChangeHelper::HashLink(secret, "b@example.com"));
    EXPECT_EQ(EmailChangeHelper::HashLink("", "a@example.com"), "");
    EXPECT_EQ(EmailChangeHelper::HashLink("not base64 !!", "a@example.com"), "");
}

TEST(EmailChangeHelperTest, IsUsableAddressTakesOrdinaryAddressesOnly) {
    EXPECT_TRUE(EmailChangeHelper::IsUsableAddress("alice@example.com"));
    EXPECT_TRUE(EmailChangeHelper::IsUsableAddress("mason+test@sub.example.co.uk"));
    EXPECT_TRUE(EmailChangeHelper::IsUsableAddress("o'brien@example.ie"));
    EXPECT_FALSE(EmailChangeHelper::IsUsableAddress(""));
    EXPECT_FALSE(EmailChangeHelper::IsUsableAddress("alice"));
    EXPECT_FALSE(EmailChangeHelper::IsUsableAddress("@example.com"));
    EXPECT_FALSE(EmailChangeHelper::IsUsableAddress("alice@"));
    EXPECT_FALSE(EmailChangeHelper::IsUsableAddress("alice@localhost"));
    EXPECT_FALSE(EmailChangeHelper::IsUsableAddress("a@b@example.com"));
    EXPECT_FALSE(EmailChangeHelper::IsUsableAddress("alice@example..com"));
    EXPECT_FALSE(EmailChangeHelper::IsUsableAddress("alice smith@example.com"));
    EXPECT_FALSE(EmailChangeHelper::IsUsableAddress("<script>@example.com"));
    EXPECT_FALSE(EmailChangeHelper::IsUsableAddress("alice@exa<mple.com"));
    EXPECT_FALSE(EmailChangeHelper::IsUsableAddress(std::string(250, 'a') + "@example.com"));
    // Reserved: nobody receives mail there (VAMP parity Phase 25).
    EXPECT_FALSE(EmailChangeHelper::IsUsableAddress("no-sign-in-5@no-sign-in.invalid"));
    EXPECT_FALSE(EmailChangeHelper::IsUsableAddress("merged-5@merged.invalid"));
}

}  // namespace
}  // namespace Auth
