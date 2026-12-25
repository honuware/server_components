#include "quick_account_helper.h"

#include <stdexcept>
#include <string>

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include "business_logic/auth/person.h"
#include "db_schema/people.h"
#include "sql_util/table_helpers/people.h"
#include "test/src/util/database_test_helper.h"
#include "util/mail/mail_helper_test_util.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"

namespace Auth {
namespace {

using ::Mail::Test::MakeTestMailHelper;
using ::Mail::Test::TestMailHelperPtr;
using ::testing::HasSubstr;

// The temporary password in a welcome email's body, which the template renders
// as <span class="password">XXXX</span>; empty when there is none.
std::string TemporaryPasswordIn(const std::string& body) {
    const std::string marker = "<span class=\"password\">";
    const auto start = body.find(marker);
    const auto end = body.find("</span>", start);
    if (start == std::string::npos || end == std::string::npos) {
        return {};
    }
    return body.substr(start + marker.size(), end - start - marker.size());
}

TEST(QuickAccountHelperTest, CreatesAccountWithPasswordAndWelcomeEmail) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("QuickAccountCreate", [&](Transaction& tx) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        TestMailHelperPtr mailHelper = MakeTestMailHelper();
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        // The welcome-email subject substitutes the studio name from branding
        // (kMailSenderName). Set it explicitly so this passes in a framework-only
        // build too (which registers no app brand default).
        secrets->AddSecretTest(Secrets::kMailSenderName, "Test Studio");
        QuickAccountHelper helper(db, secrets, mailHelper);

        QuickAccountResult result = helper.EnsureAccountWithWelcome(
            tx, "Maya", "Patel", "maya@example.com");
        EXPECT_GT(result.personId, 0);
        EXPECT_FALSE(result.alreadyExists);
        EXPECT_EQ(result.firstName, "Maya");
        EXPECT_EQ(result.lastName, "Patel");

        // The person exists, is flagged to change the temporary password,
        // and has a REAL password hash (not the empty hash that locked
        // walk-in people out before this helper existed).
        TableHelpers::People people(db);
        KeyValueTable person = people.GetPersonById(tx, result.personId);
        EXPECT_EQ(person.at(std::string(DbSchema::kPeopleEmail)),
                  "maya@example.com");
        {
            const std::string& mustChange =
                person.at(std::string(DbSchema::kPeopleMustChangePassword));
            EXPECT_TRUE(mustChange == "t" || mustChange == "true") << mustChange;
        }
        EXPECT_FALSE(person.at(std::string(DbSchema::kPeoplePasswordHash)).empty());

        // Exactly one welcome email, to the new person, carrying a password.
        ASSERT_EQ(mailHelper->GetMessages().size(), 1u);
        const auto& msg = mailHelper->GetMessages()[0];
        ASSERT_EQ(msg.GetTo().size(), 1u);
        EXPECT_EQ(msg.GetTo()[0].address, "maya@example.com");
        // Subject uses the studio name from branding (kMailSenderName), set above.
        EXPECT_EQ(msg.GetSubject(),
                  "Welcome to Test Studio - Your Account");
        EXPECT_THAT(msg.GetBodyHtml(), HasSubstr("Maya"));
    });
}

TEST(QuickAccountHelperTest, TemporaryPasswordInEmailActuallyLogsIn) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("QuickAccountPassword", [&](Transaction& tx) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        TestMailHelperPtr mailHelper = MakeTestMailHelper();
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        QuickAccountHelper helper(db, secrets, mailHelper);

        helper.EnsureAccountWithWelcome(tx, "Pat", "Lee", "pat@example.com");

        // Pull the temporary password out of the welcome email body and
        // verify it against the stored hash — the end-to-end "can this
        // person actually log in" guarantee.
        ASSERT_EQ(mailHelper->GetMessages().size(), 1u);
        const std::string temporaryPassword =
            TemporaryPasswordIn(mailHelper->GetMessages()[0].GetBodyHtml());
        ASSERT_FALSE(temporaryPassword.empty());

        PersonHelper personHelper(db);
        EXPECT_TRUE(personHelper.VerifyPassword(
            tx, "pat@example.com", temporaryPassword));
    });
}

TEST(QuickAccountHelperTest, ReusesExistingAccountWithoutEmail) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("QuickAccountReuse", [&](Transaction& tx) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        TestMailHelperPtr mailHelper = MakeTestMailHelper();
        auto secrets = Secrets::Test::MakeTestSecretsHelper();

        TableHelpers::People people(db);
        int64_t existingId = people.AddPerson(
            tx, "sam@example.com", "Sam", "Student", "existing-hash");

        QuickAccountHelper helper(db, secrets, mailHelper);
        QuickAccountResult result = helper.EnsureAccountWithWelcome(
            tx, "Different", "Name", "sam@example.com");

        // Existing account wins: same id, stored names, NO welcome email
        // (their password is whatever they already have).
        EXPECT_EQ(result.personId, existingId);
        EXPECT_TRUE(result.alreadyExists);
        EXPECT_EQ(result.firstName, "Sam");
        EXPECT_EQ(result.lastName, "Student");
        EXPECT_TRUE(mailHelper->GetMessages().empty());

        KeyValueTable person = people.GetPersonById(tx, existingId);
        EXPECT_EQ(person.at(std::string(DbSchema::kPeoplePasswordHash)),
                  "existing-hash");
    });
}

TEST(QuickAccountHelperTest, NullMailStillCreatesUsableAccount) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("QuickAccountNoMail", [&](Transaction& tx) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        QuickAccountHelper helper(db, nullptr, nullptr);

        QuickAccountResult result = helper.EnsureAccountWithWelcome(
            tx, "Quiet", "Person", "quiet@example.com");
        EXPECT_GT(result.personId, 0);
        EXPECT_FALSE(result.alreadyExists);

        // No email goes out, but the account is still real (hash +
        // must_change_password) — never an empty-hash orphan.
        TableHelpers::People people(db);
        KeyValueTable person = people.GetPersonById(tx, result.personId);
        EXPECT_FALSE(person.at(std::string(DbSchema::kPeoplePasswordHash)).empty());
        {
            const std::string& mustChange =
                person.at(std::string(DbSchema::kPeopleMustChangePassword));
            EXPECT_TRUE(mustChange == "t" || mustChange == "true") << mustChange;
        }
    });
}

// The post-creation hook fires exactly once for a newly created account,
// inside the same transaction, with the new person's id and email.
TEST(QuickAccountHelperTest, PostCreateHookInvokedWithPersonIdAndEmail) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("QuickAccountHookInvoked", [&](Transaction& tx) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        auto secrets = Secrets::Test::MakeTestSecretsHelper();

        int hookCalls = 0;
        int64_t hookPersonId = 0;
        std::string hookEmail;
        QuickAccountPostCreateHook postCreate =
            [&](Transaction&, int64_t personId, const std::string& email) {
                ++hookCalls;
                hookPersonId = personId;
                hookEmail = email;
            };
        QuickAccountHelper helper(db, secrets, nullptr, postCreate);

        QuickAccountResult result = helper.EnsureAccountWithWelcome(
            tx, "Hooky", "User", "hooky@example.com");

        EXPECT_EQ(hookCalls, 1);
        EXPECT_EQ(hookPersonId, result.personId);
        EXPECT_EQ(hookEmail, "hooky@example.com");
    });
}

// The hook must NOT fire when an existing account is reused — matching the
// pre-refactor behavior where gift processing only ran on the create path.
TEST(QuickAccountHelperTest, PostCreateHookNotInvokedWhenAccountReused) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("QuickAccountHookReuse", [&](Transaction& tx) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        auto secrets = Secrets::Test::MakeTestSecretsHelper();

        TableHelpers::People people(db);
        people.AddPerson(tx, "already@example.com", "Al", "Ready", "hash");

        int hookCalls = 0;
        QuickAccountPostCreateHook postCreate =
            [&](Transaction&, int64_t, const std::string&) { ++hookCalls; };
        QuickAccountHelper helper(db, secrets, nullptr, postCreate);

        QuickAccountResult result = helper.EnsureAccountWithWelcome(
            tx, "Different", "Name", "already@example.com");

        EXPECT_TRUE(result.alreadyExists);
        EXPECT_EQ(hookCalls, 0);
    });
}

// A throwing hook must not block or roll back the account creation — the
// "post-creation side effects can't break account creation" guarantee.
TEST(QuickAccountHelperTest, PostCreateHookExceptionDoesNotBlockAccountCreation) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("QuickAccountHookThrows", [&](Transaction& tx) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        auto secrets = Secrets::Test::MakeTestSecretsHelper();

        QuickAccountPostCreateHook postCreate =
            [](Transaction&, int64_t, const std::string&) {
                throw std::runtime_error("hook boom");
            };
        QuickAccountHelper helper(db, secrets, nullptr, postCreate);

        QuickAccountResult result = helper.EnsureAccountWithWelcome(
            tx, "Sturdy", "User", "sturdy@example.com");

        // Account still created despite the hook throwing.
        EXPECT_GT(result.personId, 0);
        EXPECT_FALSE(result.alreadyExists);
        TableHelpers::People people(db);
        KeyValueTable person = people.GetPersonById(tx, result.personId);
        EXPECT_EQ(person.at(std::string(DbSchema::kPeopleEmail)),
                  "sturdy@example.com");
    });
}

// VAMP parity Phase 25: a person without a sign-in.

TEST(QuickAccountHelperTest, AReservedAddressIsRefusedAndReusesNobody) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("QuickAccountReserved", [&](Transaction& tx) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        TestMailHelperPtr mailHelper = MakeTestMailHelper();
        QuickAccountHelper helper(db, Secrets::Test::MakeTestSecretsHelper(), mailHelper);
        TableHelpers::People people(db);
        const int64_t id = people.AddPersonWithoutSignIn(tx, "Ava", "Williams");

        EXPECT_THROW(helper.EnsureAccountWithWelcome(
            tx, "Ava", "Williams", TableHelpers::NoSignInEmail(id)), std::invalid_argument);
        EXPECT_THROW(helper.EnsureAccountWithWelcome(
            tx, "Ava", "Williams", "no-sign-in-999999@no-sign-in.invalid"), std::invalid_argument);

        EXPECT_TRUE(people.LookupPersonByEmail(tx, "no-sign-in-999999@no-sign-in.invalid").empty());
        EXPECT_TRUE(mailHelper->GetMessages().empty());
    });
}

TEST(QuickAccountHelperTest, GiveSignInTurnsThePersonIntoAnAccountThatSignsIn) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("GiveSignIn", [&](Transaction& tx) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        TestMailHelperPtr mailHelper = MakeTestMailHelper();
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        secrets->AddSecretTest(Secrets::kMailSenderName, "Test Studio");
        int hookCalls = 0;
        int64_t hookPersonId = 0;
        std::string hookEmail;
        QuickAccountHelper helper(
            db, secrets, mailHelper,
            [&](Transaction&, int64_t personId, const std::string& email) {
                ++hookCalls;
                hookPersonId = personId;
                hookEmail = email;
            });
        TableHelpers::People people(db);
        const int64_t id = people.AddPersonWithoutSignIn(tx, "Ava", "Williams");

        GiveSignInResult result = helper.GiveSignIn(tx, id, " Ava@Example.com ");

        EXPECT_TRUE(result.success);
        EXPECT_FALSE(result.addressTaken || result.addressUnusable || result.notWithoutSignIn);
        KeyValueTable person = people.GetPersonById(tx, id);
        EXPECT_EQ(person.at(std::string(DbSchema::kPeopleEmail)), "ava@example.com");
        EXPECT_EQ(person.at(std::string(DbSchema::kPeopleFirstName)), "Ava");
        EXPECT_FALSE(person.at(std::string(DbSchema::kPeopleEmailVerifiedAt)).empty());
        const std::string mustChange = person.at(std::string(DbSchema::kPeopleMustChangePassword));
        EXPECT_TRUE(mustChange == "t" || mustChange == "true") << mustChange;
        EXPECT_EQ(hookCalls, 1);
        EXPECT_EQ(hookPersonId, id);
        EXPECT_EQ(hookEmail, "ava@example.com");

        // The same welcome mail as a quick account's, to the new address, with
        // a password that signs in.
        ASSERT_EQ(mailHelper->GetMessages().size(), 1u);
        const auto& message = mailHelper->GetMessages()[0];
        ASSERT_EQ(message.GetTo().size(), 1u);
        EXPECT_EQ(message.GetTo()[0].address, "ava@example.com");
        EXPECT_EQ(message.GetSubject(), "Welcome to Test Studio - Your Account");
        const std::string password = TemporaryPasswordIn(message.GetBodyHtml());
        PersonHelper personHelper(db);
        PersonHelper::LoginAttemptResult login =
            personHelper.LoginPerson(tx, secrets, "ava@example.com", password);
        EXPECT_TRUE(login.success) << password;
        EXPECT_EQ(login.personId, id);
    });
}

TEST(QuickAccountHelperTest, GiveSignInRefusalsChangeNothing) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("GiveSignInRefusals", [&](Transaction& tx) {
        DatabaseHelper db = testDb.GetDatabaseHelper();
        TestMailHelperPtr mailHelper = MakeTestMailHelper();
        int hookCalls = 0;
        QuickAccountHelper helper(
            db, Secrets::Test::MakeTestSecretsHelper(), mailHelper,
            [&](Transaction&, int64_t, const std::string&) { ++hookCalls; });
        TableHelpers::People people(db);
        const int64_t ava = people.AddPersonWithoutSignIn(tx, "Ava", "Williams");
        const int64_t kit = people.AddPerson(tx, "kit@example.com", "Kit", "Williams", "hash");
        const KeyValueTable avaBefore = people.GetPersonById(tx, ava);
        const KeyValueTable kitBefore = people.GetPersonById(tx, kit);

        GiveSignInResult taken = helper.GiveSignIn(tx, ava, "KIT@example.com");
        EXPECT_TRUE(taken.addressTaken);
        EXPECT_FALSE(taken.success);

        for (const char* address : { "no-sign-in-999999@no-sign-in.invalid", "a@merged.invalid", "ava", "" }) {
            GiveSignInResult unusable = helper.GiveSignIn(tx, ava, address);
            EXPECT_TRUE(unusable.addressUnusable) << address;
            EXPECT_FALSE(unusable.success) << address;
        }

        for (int64_t personId : { kit, int64_t{ 0 } }) {
            GiveSignInResult hasOne = helper.GiveSignIn(tx, personId, "new@example.com");
            EXPECT_TRUE(hasOne.notWithoutSignIn) << personId;
            EXPECT_FALSE(hasOne.success) << personId;
        }

        EXPECT_EQ(people.GetPersonById(tx, ava), avaBefore);
        EXPECT_EQ(people.GetPersonById(tx, kit), kitBefore);
        EXPECT_EQ(hookCalls, 0);
        EXPECT_TRUE(mailHelper->GetMessages().empty());
    });
}

TEST(QuickAccountHelperTest, ThePlatformsSupportPersonIsNeverGivenASignIn) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("GiveSupportSignIn", [&](Transaction& tx) {
        const DatabaseHelper db = testDb.GetDatabaseHelper();
        TestMailHelperPtr mailHelper = MakeTestMailHelper();
        QuickAccountHelper helper(db, Secrets::Test::MakeTestSecretsHelper(), mailHelper);
        TableHelpers::People people(db);
        const int64_t support = people.EnsureSupportPerson(tx);
        try {
            helper.GiveSignIn(tx, support, "mine@example.com");
        } catch (const std::exception&) {
            // Refused either way.
        }
        EXPECT_TRUE(people.IsSupportPerson(tx, support));
        EXPECT_TRUE(mailHelper->GetMessages().empty());
    });
}

}  // namespace
}  // namespace Auth
