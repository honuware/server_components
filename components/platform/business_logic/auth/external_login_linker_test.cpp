#include "business_logic/auth/external_login_linker.h"

#include <optional>
#include <regex>

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include "business_logic/auth/auth_helper.h"
#include "business_logic/auth/email_change_helper.h"
#include "business_logic/auth/password_reset_helper.h"
#include "business_logic/auth/person.h"
#include "business_logic/auth/person_verify_mail_test_util.h"
#include "business_logic/person_merge/person_merge_helper.h"
#include "business_logic/person_merge/person_merge_rules.h"
#include "db_schema/people.h"
#include "sql_util/table_helpers/external_login_codes.h"
#include "sql_util/table_helpers/people.h"
#include "sql_util/table_helpers/person_external_logins.h"
#include "test/src/util/database_test_helper.h"
#include "util/mail/mail_helper_test_util.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"
#include "util/thread_pool.h"

// VAMP Phase 22.4. The rule under test: an existing account is signed into on
// a matching email alone only when Google vouched for that email. A Microsoft
// address that matches an account asks for the account's password first.

namespace Auth {
namespace {

using ::testing::HasSubstr;
using Outcome = ExternalSignInOutcome;

constexpr const char* kSite = "site-a";
constexpr int64_t kMinuteUs = 60LL * 1000000LL;

struct Fixture {
    TestDatabaseUtil& testDb;
    Transaction& transaction;
    Secrets::Test::SecretsHelperTestPtr secrets = Secrets::Test::MakeTestSecretsHelper();
    ::Mail::Test::TestMailHelperPtr mail = ::Mail::Test::MakeTestMailHelper();
    ExternalLoginLinker linker;
    TableHelpers::People people;
    TableHelpers::PersonExternalLogins logins;
    TableHelpers::ExternalLoginCodes codes;
    PersonHelper personHelper;
    int counter = 0;
    // The browser the codes are made for, and the one Finish is called from:
    // the same, unless a test changes `browserBinding` to be another browser.
    std::string startingBrowser = NewBrowserBinding();
    std::string browserBinding = startingBrowser;

    Fixture(TestDatabaseUtil& db, Transaction& txn)
        : testDb(db), transaction(txn),
          linker(db.GetDatabaseHelper()), people(db.GetDatabaseHelper()),
          logins(db.GetDatabaseHelper()), codes(db.GetDatabaseHelper()),
          personHelper(db.GetDatabaseHelper()) {}

    int64_t NowUs() {
        return std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT now_us()"));
    }

    // A person with a password, email verified.
    int64_t AddPerson(const std::string& email, const std::string& password = "right-password") {
        personHelper.CreateFullyValidatedUser(
            transaction, PersonInfo{ email, "Alice", "Smith" }, password, secrets);
        return std::stoll(people.LookupPersonByEmail(transaction, email).at("id"));
    }

    // A person who registered but never followed the verification link.
    int64_t AddUnverifiedPerson(const std::string& email, const std::string& password) {
        personHelper.PreliminaryRegisterPerson(
            transaction, secrets, mail, PersonInfo{ email, "Mallory", "Squat" }, password, false);
        return std::stoll(people.LookupPersonByEmail(transaction, email).at("id"));
    }

    // Stores a code for an identity and returns the code itself.
    std::string MakeCode(const std::string& provider, const std::string& subject,
                         const std::string& email, bool emailVerified,
                         const std::string& first = "Pat", const std::string& last = "Lee",
                         const std::string& site = kSite, int64_t lifetimeUs = 5 * kMinuteUs) {
        const std::string code = "code-" + std::to_string(++counter) + "-" + subject;
        TableHelpers::ExternalLoginCodeIdentity identity;
        identity.provider = provider;
        identity.subject = subject;
        identity.email = email;
        identity.emailVerified = emailVerified;
        identity.firstName = first;
        identity.lastName = last;
        codes.AddCode(transaction,
                      HashExternalLoginCode(code, HashBrowserBinding(startingBrowser)),
                      identity, site, NowUs() + lifetimeUs);
        return code;
    }

    ExternalSignInResult Finish(const std::string& code, const std::string& password = "",
                                const std::string& first = "", const std::string& last = "",
                                const ExternalSignInPersonGuard& guard = nullptr,
                                const std::string& site = kSite) {
        ExternalSignInRequest request;
        request.code = code;
        request.siteKey = site;
        request.browserBinding = browserBinding;
        request.password = password;
        request.firstName = first;
        request.lastName = last;
        return linker.Finish(transaction, secrets, mail, request, guard);
    }

    bool CodeIsLive(const std::string& code) {
        return !codes.FindLive(
            transaction, HashExternalLoginCode(code, HashBrowserBinding(startingBrowser)),
            kSite).empty();
    }

    int64_t LinkCount(int64_t personId) { return logins.CountForPerson(transaction, personId); }
};

template <typename Body>
void WithFixture(const char* name, Body body) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction(name, [&](Transaction& transaction) {
        Fixture fixture(testDb, transaction);
        body(fixture);
    });
}

TEST(ExternalLoginLinkerTest, ACodeThatDoesNotExistIsInvalid) {
    WithFixture("LinkerNoCode", [](Fixture& f) {
        EXPECT_EQ(f.Finish("no-such-code").outcome, Outcome::InvalidCode);
        EXPECT_EQ(f.Finish("").outcome, Outcome::InvalidCode);
    });
}

TEST(ExternalLoginLinkerTest, ACodeWorksOnceOnly) {
    WithFixture("LinkerCodeOnce", [](Fixture& f) {
        f.AddPerson("alice@example.com");
        const std::string code = f.MakeCode("google", "g-1", "alice@example.com", true);
        EXPECT_EQ(f.Finish(code).outcome, Outcome::SignedIn);
        EXPECT_EQ(f.Finish(code).outcome, Outcome::InvalidCode);
    });
}

TEST(ExternalLoginLinkerTest, ALateCodeIsInvalid) {
    WithFixture("LinkerCodeLate", [](Fixture& f) {
        f.AddPerson("alice@example.com");
        const std::string code = f.MakeCode(
            "google", "g-1", "alice@example.com", true, "Pat", "Lee", kSite, -kMinuteUs);
        EXPECT_EQ(f.Finish(code).outcome, Outcome::InvalidCode);
    });
}

TEST(ExternalLoginLinkerTest, ACodeIsInvalidOnAnotherSite) {
    WithFixture("LinkerCodeOtherSite", [](Fixture& f) {
        f.AddPerson("alice@example.com");
        const std::string code = f.MakeCode("google", "g-1", "alice@example.com", true);
        EXPECT_EQ(f.Finish(code, "", "", "", nullptr, "site-b").outcome, Outcome::InvalidCode);
        EXPECT_TRUE(f.CodeIsLive(code)) << "still good on its own site";
        EXPECT_EQ(f.Finish(code).outcome, Outcome::SignedIn);
    });
}

// The crafted-link attack: someone starts a Microsoft sign-in with an
// identity whose address is a member's, and sends the member the code. The
// member's browser didn't start that sign-in, so the code isn't found there:
// no password step, and no link, whatever password arrives.
TEST(ExternalLoginLinkerTest, ACodeFromAnotherBrowserIsInvalidBeforeAnyPasswordIsChecked) {
    WithFixture("LinkerOtherBrowserPassword", [](Fixture& f) {
        const int64_t personId = f.AddPerson("alice@example.com");
        const std::string code = f.MakeCode("microsoft", "tid.attacker", "alice@example.com", false);

        f.browserBinding = NewBrowserBinding();
        EXPECT_EQ(f.Finish(code).outcome, Outcome::InvalidCode) << "no password step";
        EXPECT_EQ(f.Finish(code, "right-password").outcome, Outcome::InvalidCode);
        EXPECT_EQ(f.Finish(code, "not-the-password").outcome, Outcome::InvalidCode);
        EXPECT_EQ(f.LinkCount(personId), 0);
        EXPECT_EQ(f.people.GetPersonById(f.transaction, personId)
                      .at(std::string(DbSchema::kPeopleFailedLoginAttempts)), "0")
            << "the password was never checked";

        f.browserBinding = "";
        EXPECT_EQ(f.Finish(code, "right-password").outcome, Outcome::InvalidCode)
            << "a browser with no binding at all";
        EXPECT_EQ(f.LinkCount(personId), 0);

        // The code is untouched, and still the starting browser's.
        EXPECT_TRUE(f.CodeIsLive(code));
        f.browserBinding = f.startingBrowser;
        EXPECT_EQ(f.Finish(code).outcome, Outcome::PasswordRequired);
    });
}

// The login-CSRF variant: a code for an identity already linked to the
// sender's own account would sign the opener's browser in as the sender.
TEST(ExternalLoginLinkerTest, ACodeForAnExistingLinkFromAnotherBrowserSignsNoOneIn) {
    WithFixture("LinkerOtherBrowserLink", [](Fixture& f) {
        const int64_t personId = f.AddPerson("mallory@example.com");
        f.logins.AddLink(f.transaction, personId, "microsoft", "tid.mallory", "mallory@example.com");
        const std::string code = f.MakeCode("microsoft", "tid.mallory", "mallory@example.com", false);

        f.browserBinding = NewBrowserBinding();
        ExternalSignInResult result = f.Finish(code);

        EXPECT_EQ(result.outcome, Outcome::InvalidCode);
        EXPECT_EQ(result.personId, 0);
        EXPECT_TRUE(f.CodeIsLive(code));
    });
}

TEST(ExternalLoginLinkerTest, AnExistingLinkSignsStraightIn) {
    WithFixture("LinkerExistingLink", [](Fixture& f) {
        const int64_t personId = f.AddPerson("alice@example.com");
        f.logins.AddLink(f.transaction, personId, "microsoft", "tid.oid", "old@example.com");

        // Microsoft, and the address on the token is not even the account's:
        // the link, not the address, says who this is.
        const std::string code = f.MakeCode("microsoft", "tid.oid", "someone-else@example.com", false);
        ExternalSignInResult result = f.Finish(code);

        EXPECT_EQ(result.outcome, Outcome::SignedIn);
        EXPECT_EQ(result.personId, personId);
        EXPECT_EQ(result.email, "alice@example.com");
        EXPECT_FALSE(result.linkedNow);
        EXPECT_FALSE(result.newAccount);
        EXPECT_EQ(f.LinkCount(personId), 1);
        EXPECT_EQ(
            f.logins.FindBySubject(f.transaction, "microsoft", "tid.oid").at("email"),
            "someone-else@example.com") << "the address is kept as last given";
    });
}

TEST(ExternalLoginLinkerTest, AVerifiedGoogleEmailSignsIntoTheAccountWithThatEmailAndLinks) {
    WithFixture("LinkerGoogleMatch", [](Fixture& f) {
        const int64_t personId = f.AddPerson("alice@example.com");
        const std::string code = f.MakeCode("google", "g-1", "Alice@Example.com", true);

        ExternalSignInResult result = f.Finish(code);

        EXPECT_EQ(result.outcome, Outcome::SignedIn);
        EXPECT_EQ(result.personId, personId);
        EXPECT_TRUE(result.linkedNow);
        EXPECT_FALSE(result.newAccount);
        EXPECT_EQ(f.LinkCount(personId), 1);
        EXPECT_FALSE(f.CodeIsLive(code));
        // The password still works: Google didn't take it away.
        EXPECT_TRUE(f.linker.HasPassword(f.transaction, personId));
    });
}

TEST(ExternalLoginLinkerTest, AGoogleSignInTheSecondTimeSignsInOnTheLink) {
    WithFixture("LinkerGoogleTwice", [](Fixture& f) {
        const int64_t personId = f.AddPerson("alice@example.com");
        EXPECT_TRUE(f.Finish(f.MakeCode("google", "g-1", "alice@example.com", true)).linkedNow);

        // Even after the account's address changed, the link finds it.
        f.people.UpdatePerson(f.transaction, personId, { {"email", "alice-new@example.com"} });
        ExternalSignInResult second =
            f.Finish(f.MakeCode("google", "g-1", "alice@example.com", true));
        EXPECT_EQ(second.outcome, Outcome::SignedIn);
        EXPECT_EQ(second.personId, personId);
        EXPECT_FALSE(second.linkedNow);
    });
}

TEST(ExternalLoginLinkerTest, GoogleVerifyingAnUnverifiedAccountTakesAwayThePasswordSomeoneElseSet) {
    WithFixture("LinkerGoogleSquatter", [](Fixture& f) {
        // Someone registered the owner's address, set their own password and
        // never verified it. The owner turns up with Google.
        const int64_t personId = f.AddUnverifiedPerson("owner@example.com", "squatters-password");
        EXPECT_TRUE(f.linker.HasPassword(f.transaction, personId));

        ExternalSignInResult result =
            f.Finish(f.MakeCode("google", "g-owner", "owner@example.com", true));

        EXPECT_EQ(result.outcome, Outcome::SignedIn);
        EXPECT_EQ(result.personId, personId);
        EXPECT_FALSE(f.people.GetPersonById(f.transaction, personId).at("email_verified_at").empty());
        EXPECT_FALSE(f.linker.HasPassword(f.transaction, personId))
            << "the squatter's password is gone";
        EXPECT_FALSE(f.personHelper.VerifyPassword(
            f.transaction, "owner@example.com", "squatters-password"));
    });
}

TEST(ExternalLoginLinkerTest, GoogleVerifyingAnUnverifiedAccountTakesAwayTheLinksSomeoneElseMade) {
    WithFixture("LinkerGoogleSquatterLinks", [](Fixture& f) {
        // A Microsoft tenant's admin claimed the owner's address, signed in
        // and gave a name: an unverified account with their link.
        const std::string squatterCode = f.MakeCode("microsoft", "tid.squatter", "owner@example.com", false);
        ExternalSignInResult made = f.Finish(squatterCode, "", "Mallory", "Squat");
        ASSERT_EQ(made.outcome, Outcome::VerifyEmail);
        const int64_t personId = made.personId;
        ASSERT_EQ(f.LinkCount(personId), 1);

        // The owner turns up with Google, which vouches for the address.
        ExternalSignInResult owner =
            f.Finish(f.MakeCode("google", "g-owner", "owner@example.com", true));
        EXPECT_EQ(owner.outcome, Outcome::SignedIn);
        EXPECT_EQ(owner.personId, personId);

        // Only the owner's own link is left, and the squatter's is not a way in.
        EXPECT_EQ(f.LinkCount(personId), 1);
        EXPECT_TRUE(f.logins.FindBySubject(f.transaction, "microsoft", "tid.squatter").empty());
        ExternalSignInResult again = f.Finish(
            f.MakeCode("microsoft", "tid.squatter", "owner@example.com", false));
        EXPECT_NE(again.outcome, Outcome::SignedIn);
        EXPECT_EQ(again.outcome, Outcome::PasswordRequired);
    });
}

TEST(ExternalLoginLinkerTest, AGoogleEmailGoogleDidNotVouchForAsksForThePassword) {
    WithFixture("LinkerGoogleUnvouched", [](Fixture& f) {
        const int64_t personId = f.AddPerson("alice@example.com");
        const std::string code = f.MakeCode("google", "g-1", "alice@example.com", false);

        ExternalSignInResult result = f.Finish(code);

        EXPECT_EQ(result.outcome, Outcome::PasswordRequired);
        EXPECT_EQ(f.LinkCount(personId), 0);
        EXPECT_TRUE(f.CodeIsLive(code));
    });
}

TEST(ExternalLoginLinkerTest, AMicrosoftEmailMatchNeverSignsInWithoutThePassword) {
    WithFixture("LinkerMicrosoftNoPassword", [](Fixture& f) {
        const int64_t personId = f.AddPerson("alice@example.com");
        // Microsoft's token may even claim the address is verified; the code
        // for a Microsoft identity never carries that as true, and if it did
        // the linker would still not believe it.
        for (bool claimedVerified : { false, true }) {
            const std::string code =
                f.MakeCode("microsoft", "tid.oid", "alice@example.com", claimedVerified);
            ExternalSignInResult result = f.Finish(code);
            EXPECT_EQ(result.outcome, Outcome::PasswordRequired) << claimedVerified;
            EXPECT_EQ(result.personId, 0) << "no one is signed in";
            EXPECT_EQ(f.LinkCount(personId), 0);
            EXPECT_TRUE(f.CodeIsLive(code));
        }
    });
}

TEST(ExternalLoginLinkerTest, TheMicrosoftPasswordStepLinksOnlyWhenThePasswordIsRight) {
    WithFixture("LinkerMicrosoftPassword", [](Fixture& f) {
        const int64_t personId = f.AddPerson("alice@example.com");
        const std::string code = f.MakeCode("microsoft", "tid.oid", "alice@example.com", false);

        ExternalSignInResult wrong = f.Finish(code, "wrong-password");
        EXPECT_EQ(wrong.outcome, Outcome::Refused);
        EXPECT_EQ(f.LinkCount(personId), 0);
        EXPECT_TRUE(f.CodeIsLive(code)) << "a typo can be tried again";

        ExternalSignInResult right = f.Finish(code, "right-password");
        EXPECT_EQ(right.outcome, Outcome::SignedIn);
        EXPECT_EQ(right.personId, personId);
        EXPECT_TRUE(right.linkedNow);
        EXPECT_EQ(f.LinkCount(personId), 1);
        EXPECT_FALSE(f.CodeIsLive(code));

        // From then on the link signs in with no password.
        ExternalSignInResult again =
            f.Finish(f.MakeCode("microsoft", "tid.oid", "alice@example.com", false));
        EXPECT_EQ(again.outcome, Outcome::SignedIn);
        EXPECT_FALSE(again.linkedNow);
    });
}

TEST(ExternalLoginLinkerTest, TheStickyLockoutStillAppliesToThePasswordStep) {
    WithFixture("LinkerMicrosoftLockout", [](Fixture& f) {
        f.secrets->AddSecret(f.transaction, Secrets::kAuthAccountLockoutAfterFailures, "2");
        const int64_t personId = f.AddPerson("alice@example.com");
        const std::string code = f.MakeCode("microsoft", "tid.oid", "alice@example.com", false);

        EXPECT_EQ(f.Finish(code, "wrong-1").outcome, Outcome::Refused);
        EXPECT_EQ(f.Finish(code, "wrong-2").outcome, Outcome::Refused);
        // Locked: even the right password is refused now.
        EXPECT_EQ(f.Finish(code, "right-password").outcome, Outcome::Refused);
        EXPECT_EQ(f.LinkCount(personId), 0);
    });
}

TEST(ExternalLoginLinkerTest, AnAccountWithNoPasswordCanNotBeEnteredThroughThePasswordStep) {
    WithFixture("LinkerMicrosoftPasswordless", [](Fixture& f) {
        // A Google-made account has no password; an empty or any password
        // against it must never work.
        const int64_t personId =
            f.Finish(f.MakeCode("google", "g-1", "alice@example.com", true, "Alice", "Smith"),
                     "", "Alice", "Smith").personId;
        ASSERT_GT(personId, 0);
        const std::string code = f.MakeCode("microsoft", "tid.oid", "alice@example.com", false);
        EXPECT_EQ(f.Finish(code, "anything").outcome, Outcome::Refused);
        EXPECT_EQ(f.Finish(code, " ").outcome, Outcome::Refused);
        EXPECT_EQ(f.LinkCount(personId), 1) << "only the Google link";
    });
}

// Security finding S3: a member asks to move their account to an address they
// don't own (someone else's Gmail) and never confirms it. When that address's
// real owner continues with Google, Google vouches for the address, but no
// account has it: the owner is asked for a name for an account of their own,
// and never lands in the member's.
TEST(ExternalLoginLinkerTest, AnUnconfirmedEmailChangeDoesNotLetGoogleIntoTheAccount) {
    WithFixture("LinkerPendingEmailChange", [](Fixture& f) {
        const int64_t memberId = f.AddPerson("member@example.com");
        EmailChangeHelper emailChange(f.testDb.GetDatabaseHelper());
        ASSERT_EQ(emailChange.RequestChange(
                      f.transaction, f.secrets, nullptr, memberId,
                      "right-password", "owner@gmail.example.com"),
                  EmailChangeRequestOutcome::Mailed);

        const std::string code =
            f.MakeCode("google", "g-owner", "owner@gmail.example.com", true, "Olivia", "Owner");
        ExternalSignInResult result = f.Finish(code);

        EXPECT_EQ(result.outcome, Outcome::NameRequired);
        EXPECT_NE(result.personId, memberId);
        EXPECT_EQ(f.LinkCount(memberId), 0);
        EXPECT_EQ(f.people.GetPersonById(f.transaction, memberId).at("email"),
                  "member@example.com");
    });
}

TEST(ExternalLoginLinkerTest, NoMatchingAccountAsksForANameAndCreatesNothing) {
    WithFixture("LinkerNameRequired", [](Fixture& f) {
        const std::string code = f.MakeCode("google", "g-new", "new@example.com", true, "Nia", "Park");

        ExternalSignInResult result = f.Finish(code);

        EXPECT_EQ(result.outcome, Outcome::NameRequired);
        EXPECT_EQ(result.firstName, "Nia");
        EXPECT_EQ(result.lastName, "Park");
        EXPECT_TRUE(f.people.LookupPersonByEmail(f.transaction, "new@example.com").empty());
        EXPECT_TRUE(f.CodeIsLive(code));
    });
}

TEST(ExternalLoginLinkerTest, ABlankOrHugeNameIsNotAName) {
    WithFixture("LinkerBadName", [](Fixture& f) {
        const std::string code = f.MakeCode("google", "g-new", "new@example.com", true);
        EXPECT_EQ(f.Finish(code, "", "  ", "Park").outcome, Outcome::NameRequired);
        EXPECT_EQ(f.Finish(code, "", "Nia", "").outcome, Outcome::NameRequired);
        EXPECT_EQ(f.Finish(code, "", std::string(101, 'x'), "Park").outcome, Outcome::NameRequired);
        EXPECT_TRUE(f.people.LookupPersonByEmail(f.transaction, "new@example.com").empty());
    });
}

TEST(ExternalLoginLinkerTest, AGoogleNewAccountIsVerifiedHasNoPasswordAndIsLinked) {
    WithFixture("LinkerGoogleNew", [](Fixture& f) {
        const std::string code = f.MakeCode("google", "g-new", "new@example.com", true);

        ExternalSignInResult result = f.Finish(code, "", "Nia", "Park");

        EXPECT_EQ(result.outcome, Outcome::SignedIn);
        EXPECT_TRUE(result.newAccount);
        EXPECT_TRUE(result.linkedNow);
        KeyValueTable person = f.people.GetPersonById(f.transaction, result.personId);
        EXPECT_EQ(person.at("first_name"), "Nia");
        EXPECT_EQ(person.at("last_name"), "Park");
        EXPECT_EQ(person.at("email"), "new@example.com");
        EXPECT_FALSE(person.at("email_verified_at").empty());
        EXPECT_FALSE(f.linker.HasPassword(f.transaction, result.personId));
        EXPECT_EQ(f.LinkCount(result.personId), 1);
        EXPECT_EQ(f.mail->GetMessages().size(), 0u) << "no verification mail: Google vouched";
    });
}

TEST(ExternalLoginLinkerTest, AMicrosoftNewAccountGetsTheUsualVerificationEmailAndNoSession) {
    WithFixture("LinkerMicrosoftNew", [](Fixture& f) {
        const std::string code = f.MakeCode("microsoft", "tid.oid", "new@example.com", false);

        ExternalSignInResult result = f.Finish(code, "", "Nia", "Park");

        EXPECT_EQ(result.outcome, Outcome::VerifyEmail);
        EXPECT_TRUE(result.newAccount);
        EXPECT_GT(result.personId, 0);
        KeyValueTable person = f.people.GetPersonById(f.transaction, result.personId);
        EXPECT_TRUE(person.at("email_verified_at").empty());
        EXPECT_FALSE(f.linker.HasPassword(f.transaction, result.personId));
        EXPECT_EQ(f.LinkCount(result.personId), 1);
        ASSERT_EQ(f.mail->GetMessages().size(), 1u);
        EXPECT_EQ(f.mail->GetMessages()[0].GetTo()[0].address, "new@example.com");

        // Signing in again before the link is followed: still no session.
        ExternalSignInResult again =
            f.Finish(f.MakeCode("microsoft", "tid.oid", "new@example.com", false));
        EXPECT_EQ(again.outcome, Outcome::VerifyEmail);
        EXPECT_FALSE(again.newAccount);
    });
}

TEST(ExternalLoginLinkerTest, ActivatingAnAccountTakesAwayTheMicrosoftLinkItWasMadeWith) {
    WithFixture("LinkerMicrosoftActivated", [](Fixture& f) {
        // A Microsoft tenant's admin claimed the owner's address and gave a
        // name. The owner gets the activation mail, and follows it.
        ExternalSignInResult made = f.Finish(
            f.MakeCode("microsoft", "tid.squatter", "owner@example.com", false),
            "", "Mallory", "Squat");
        ASSERT_EQ(made.outcome, Outcome::VerifyEmail);
        ASSERT_EQ(f.LinkCount(made.personId), 1);
        ASSERT_EQ(f.mail->GetMessages().size(), 1u);
        const std::string secret = Auth::Mail::Test::GetEncodedToken(
            f.secrets, "owner@example.com", "Mallory", "Squat",
            f.mail->GetMessages()[0].GetBodyHtml());

        f.personHelper.VerifyPersonEmail(f.transaction, f.secrets, "owner@example.com", secret);

        EXPECT_TRUE(f.personHelper.IsPerson(f.transaction, "owner@example.com"));
        EXPECT_TRUE(f.logins.ListForPerson(f.transaction, made.personId).empty());
        // The maker is asked for a password the account doesn't have.
        const std::string again =
            f.MakeCode("microsoft", "tid.squatter", "owner@example.com", false);
        EXPECT_EQ(f.Finish(again).outcome, Outcome::PasswordRequired);
        EXPECT_EQ(f.Finish(again, "a guess").outcome, Outcome::Refused);
        EXPECT_EQ(f.LinkCount(made.personId), 0);
    });
}

TEST(ExternalLoginLinkerTest, ResettingThePasswordTakesAwayTheMicrosoftLinkTheAccountWasMadeWith) {
    WithFixture("LinkerMicrosoftReset", [](Fixture& f) {
        ExternalSignInResult made = f.Finish(
            f.MakeCode("microsoft", "tid.squatter", "owner@example.com", false),
            "", "Mallory", "Squat");
        ASSERT_EQ(made.outcome, Outcome::VerifyEmail);

        // The owner can't register the taken address, so uses Forgot password.
        PasswordResetHelper reset(f.testDb.GetDatabaseHelper());
        auto resetMail = ::Mail::Test::MakeTestMailHelper();
        ASSERT_EQ(reset.RequestReset(f.transaction, f.secrets, resetMail, "owner@example.com"),
                  made.personId);
        ThreadPool::GetInstance().Shutdown();
        ASSERT_EQ(resetMail->GetMessages().size(), 1u);
        const std::string body = resetMail->GetMessages()[0].GetBodyHtml();
        std::smatch match;
        ASSERT_TRUE(std::regex_search(body, match, std::regex("secret=([A-Za-z0-9_-]+)")));
        ASSERT_EQ(reset.CompleteReset(f.transaction, f.secrets, "owner@example.com",
                                      match[1].str(), "owners-password").outcome,
                  PasswordResetOutcome::Success);

        EXPECT_TRUE(f.logins.ListForPerson(f.transaction, made.personId).empty());
        EXPECT_EQ(
            f.Finish(f.MakeCode("microsoft", "tid.squatter", "owner@example.com", false)).outcome,
            Outcome::PasswordRequired);

        // The owner's own Microsoft account links with the password they set.
        ExternalSignInResult owner = f.Finish(
            f.MakeCode("microsoft", "tid.owner", "owner@example.com", false), "owners-password");
        EXPECT_EQ(owner.outcome, Outcome::SignedIn);
        EXPECT_EQ(owner.personId, made.personId);
        EXPECT_TRUE(owner.linkedNow);
    });
}

TEST(ExternalLoginLinkerTest, ADeactivatedAccountIsRefusedOnAnExistingLink) {
    WithFixture("LinkerGuardLink", [](Fixture& f) {
        const int64_t personId = f.AddPerson("alice@example.com");
        f.logins.AddLink(f.transaction, personId, "google", "g-1", "alice@example.com");
        auto deny = [](Transaction&, int64_t) { return false; };

        const std::string code = f.MakeCode("google", "g-1", "alice@example.com", true);
        EXPECT_EQ(f.Finish(code, "", "", "", deny).outcome, Outcome::Refused);
        EXPECT_FALSE(f.CodeIsLive(code)) << "a refusal spends the code";
    });
}

TEST(ExternalLoginLinkerTest, ADeactivatedAccountIsRefusedOnAFirstLinkToo) {
    WithFixture("LinkerGuardFirst", [](Fixture& f) {
        const int64_t personId = f.AddPerson("alice@example.com");
        auto deny = [](Transaction&, int64_t) { return false; };

        EXPECT_EQ(
            f.Finish(f.MakeCode("google", "g-1", "alice@example.com", true), "", "", "", deny).outcome,
            Outcome::Refused);
        EXPECT_EQ(
            f.Finish(f.MakeCode("microsoft", "t.o", "alice@example.com", false),
                     "right-password", "", "", deny).outcome,
            Outcome::Refused);
        EXPECT_EQ(f.LinkCount(personId), 0);
    });
}

TEST(ExternalLoginLinkerTest, TheGuardIsToldWhichPerson) {
    WithFixture("LinkerGuardPerson", [](Fixture& f) {
        const int64_t alice = f.AddPerson("alice@example.com");
        const int64_t bob = f.AddPerson("bob@example.com");
        auto onlyBob = [bob](Transaction&, int64_t personId) { return personId == bob; };

        EXPECT_EQ(
            f.Finish(f.MakeCode("google", "g-a", "alice@example.com", true), "", "", "", onlyBob).outcome,
            Outcome::Refused);
        EXPECT_EQ(
            f.Finish(f.MakeCode("google", "g-b", "bob@example.com", true), "", "", "", onlyBob).personId,
            bob);
        (void)alice;
    });
}

TEST(ExternalLoginLinkerTest, AnIdentityWithNoUsableEmailIsRefused) {
    WithFixture("LinkerNoEmail", [](Fixture& f) {
        EXPECT_EQ(f.Finish(f.MakeCode("google", "g-1", "", true)).outcome, Outcome::Refused);
        EXPECT_EQ(f.Finish(f.MakeCode("microsoft", "t.o", "not-an-address", false)).outcome,
                  Outcome::Refused);
    });
}

TEST(ExternalLoginLinkerTest, LastWayInIsNeverRemoved) {
    WithFixture("LinkerRemoveLast", [](Fixture& f) {
        const int64_t personId =
            f.Finish(f.MakeCode("google", "g-1", "pat@example.com", true), "", "Pat", "Lee").personId;
        const int64_t linkId = std::stoll(f.logins.ListForPerson(f.transaction, personId)[0].at("id"));

        EXPECT_EQ(f.linker.RemoveLink(f.transaction, personId, linkId), RemoveLinkOutcome::LastWayIn);
        EXPECT_EQ(f.LinkCount(personId), 1);
    });
}

TEST(ExternalLoginLinkerTest, ALinkIsRemovedWhenThereIsAPasswordOrAnotherLink) {
    WithFixture("LinkerRemoveOk", [](Fixture& f) {
        const int64_t withPassword = f.AddPerson("alice@example.com");
        const int64_t onlyLink =
            f.logins.AddLink(f.transaction, withPassword, "google", "g-1", "alice@example.com");
        EXPECT_EQ(f.linker.RemoveLink(f.transaction, withPassword, onlyLink), RemoveLinkOutcome::Removed);
        EXPECT_EQ(f.LinkCount(withPassword), 0);

        // No password, but two links: either may go, then the other may not.
        const int64_t passwordless =
            f.Finish(f.MakeCode("google", "g-2", "pat@example.com", true), "", "Pat", "Lee").personId;
        const int64_t second =
            f.logins.AddLink(f.transaction, passwordless, "microsoft", "t.o", "pat@example.com");
        EXPECT_EQ(f.linker.RemoveLink(f.transaction, passwordless, second), RemoveLinkOutcome::Removed);
        const int64_t remaining = std::stoll(f.logins.ListForPerson(f.transaction, passwordless)[0].at("id"));
        EXPECT_EQ(f.linker.RemoveLink(f.transaction, passwordless, remaining), RemoveLinkOutcome::LastWayIn);
    });
}

TEST(ExternalLoginLinkerTest, ALinkThatIsNotThePersonsIsNotFound) {
    WithFixture("LinkerRemoveStranger", [](Fixture& f) {
        const int64_t alice = f.AddPerson("alice@example.com");
        const int64_t bob = f.AddPerson("bob@example.com");
        const int64_t alicesLink =
            f.logins.AddLink(f.transaction, alice, "google", "g-1", "alice@example.com");

        EXPECT_EQ(f.linker.RemoveLink(f.transaction, bob, alicesLink), RemoveLinkOutcome::NotFound);
        EXPECT_EQ(f.linker.RemoveLink(f.transaction, bob, 999999), RemoveLinkOutcome::NotFound);
        EXPECT_EQ(f.LinkCount(alice), 1);
    });
}

TEST(ExternalLoginLinkerTest, HasPasswordIsTrueOnlyForAnAccountWithOne) {
    WithFixture("LinkerHasPassword", [](Fixture& f) {
        const int64_t alice = f.AddPerson("alice@example.com");
        EXPECT_TRUE(f.linker.HasPassword(f.transaction, alice));
        f.people.UpdatePassword(f.transaction, alice, "");
        EXPECT_FALSE(f.linker.HasPassword(f.transaction, alice));
        EXPECT_FALSE(f.linker.HasPassword(f.transaction, 999999));
    });
}

TEST(ExternalLoginLinkerTest, TheCodeHashIsStableAndHidesTheCode) {
    const std::string binding = HashBrowserBinding(NewBrowserBinding());
    // The hash is hex, so a code of only a to f and digits, such as "abc", can turn up
    // in it by chance. This one can't: it has letters that hex doesn't.
    const std::string code = "sign-in-code-1";
    const std::string hash = HashExternalLoginCode(code, binding);
    EXPECT_EQ(hash, HashExternalLoginCode(code, binding));
    EXPECT_NE(hash, HashExternalLoginCode("sign-in-code-2", binding));
    EXPECT_TRUE(std::regex_match(hash, std::regex("[0-9a-f]{64}"))) << hash;
    EXPECT_THAT(hash, ::testing::Not(HasSubstr(code)));
    EXPECT_THAT(hash, ::testing::Not(HasSubstr(binding)));
}

TEST(ExternalLoginLinkerTest, TheCodeHashDependsOnTheBrowserBinding) {
    const std::string one = HashBrowserBinding(NewBrowserBinding());
    const std::string other = HashBrowserBinding(NewBrowserBinding());
    EXPECT_NE(HashExternalLoginCode("abc", one), HashExternalLoginCode("abc", other));
    EXPECT_NE(HashExternalLoginCode("abc", one), HashExternalLoginCode("abc", ""));
}

TEST(ExternalLoginLinkerTest, ABrowserBindingIsRandomAndWellFormedAndSoIsItsHash) {
    const std::string one = NewBrowserBinding();
    const std::string other = NewBrowserBinding();
    EXPECT_NE(one, other);
    EXPECT_EQ(one.size(), 43u);
    EXPECT_TRUE(IsWellFormedBrowserBinding(one));
    EXPECT_TRUE(IsWellFormedBrowserBinding(HashBrowserBinding(one)));
    EXPECT_EQ(HashBrowserBinding(one), HashBrowserBinding(one));
    EXPECT_NE(HashBrowserBinding(one), HashBrowserBinding(other));
    EXPECT_NE(HashBrowserBinding(one), one);

    EXPECT_FALSE(IsWellFormedBrowserBinding(""));
    EXPECT_FALSE(IsWellFormedBrowserBinding(one.substr(1)));
    EXPECT_FALSE(IsWellFormedBrowserBinding(one + "A"));
    EXPECT_FALSE(IsWellFormedBrowserBinding("=" + one.substr(1)));
    EXPECT_FALSE(IsWellFormedBrowserBinding("." + one.substr(1)));
}

// Someone makes a second account under a member's name through Microsoft, and
// staff merge it into the member's. Their Microsoft account must not then sign
// them in as the member.
TEST(ExternalLoginLinkerTest, TheSignInOfAnAccountMergedAwayDoesNotSignInAsTheKeptAccount) {
    WithFixture("LinkerAfterMerge", [](Fixture& f) {
        const int64_t kept = f.AddPerson("pat@example.com");
        const int64_t duplicate = f.AddPerson("other-pat@example.com");
        f.logins.AddLink(f.transaction, duplicate, "microsoft", "t.other", "other-pat@example.com");
        const ExternalSignInResult before = f.Finish(
            f.MakeCode("microsoft", "t.other", "other-pat@example.com", false));
        ASSERT_EQ(before.outcome, Outcome::SignedIn);
        ASSERT_EQ(before.personId, duplicate);

        PersonMerge::PersonMergeHelper merger(
            f.testDb.GetDatabaseHelper(), PersonMerge::PersonMergeRules::Framework());
        const PersonMerge::MergeResult merge =
            merger.Merge(f.transaction, kept, duplicate, std::nullopt);
        ASSERT_TRUE(merge.Ok()) << merge.message;

        const ExternalSignInResult after = f.Finish(
            f.MakeCode("microsoft", "t.other", "other-pat@example.com", false));
        // A stranger to the studio again: asked for a name, signed in as nobody.
        EXPECT_EQ(after.outcome, Outcome::NameRequired);
        EXPECT_NE(after.personId, kept);
        EXPECT_EQ(f.LinkCount(kept), 0);
    });
}

// ---- people without a sign-in (VAMP parity Phase 25) ----

TEST(ExternalLoginLinkerTest, AVouchedPlaceholderAddressIsRefusedAndLinksNothing) {
    WithFixture("LinkerNoSignInVouched", [](Fixture& f) {
        const int64_t id = f.people.AddPersonWithoutSignIn(f.transaction, "Ava", "Williams");
        const std::string code = f.MakeCode("google", "g-1", TableHelpers::NoSignInEmail(id), true);

        const ExternalSignInResult result = f.Finish(code);

        EXPECT_EQ(result.outcome, Outcome::Refused);
        EXPECT_EQ(result.personId, 0);
        EXPECT_EQ(f.LinkCount(id), 0);
        EXPECT_FALSE(f.CodeIsLive(code));
    });
}

// The address of a person who doesn't exist yet: an account there would stop
// them from ever being added.
TEST(ExternalLoginLinkerTest, NoAccountIsMadeAtAReservedAddress) {
    WithFixture("LinkerReservedNew", [](Fixture& f) {
        for (const std::string& email : {
                 std::string("no-sign-in-999999@no-sign-in.invalid"),
                 std::string("Merged-999999@Merged.INVALID") }) {
            for (const std::string& provider : { std::string("google"), std::string("microsoft") }) {
                const std::string code = f.MakeCode(provider, "s-" + email, email, provider == "google");
                EXPECT_EQ(f.Finish(code, "", "Pat", "Lee").outcome, Outcome::Refused) << provider << email;
                EXPECT_TRUE(f.people.LookupPersonByEmail(f.transaction, email).empty()) << provider << email;
            }
        }
        EXPECT_TRUE(f.mail->GetMessages().empty());
    });
}

TEST(ExternalLoginLinkerTest, ALinkOfAPersonWithoutASignInIsRefusedWhateverTheGuardSays) {
    WithFixture("LinkerNoSignInLinked", [](Fixture& f) {
        const int64_t id = f.people.AddPersonWithoutSignIn(f.transaction, "Ava", "Williams");
        f.logins.AddLink(f.transaction, id, "google", "g-1", "ava@example.com");
        const std::string code = f.MakeCode("google", "g-1", "ava@example.com", true);

        const ExternalSignInResult result =
            f.Finish(code, "", "", "", [](Transaction&, int64_t) { return true; });

        EXPECT_EQ(result.outcome, Outcome::Refused);
        EXPECT_EQ(result.personId, 0);
    });
}

}  // namespace
}  // namespace Auth
