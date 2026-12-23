#include "sql_util/table_helpers/person_external_logins.h"

#include <gtest/gtest.h>

#include "db_schema/person_external_logins.h"
#include "sql_util/table_helpers/people.h"
#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

int64_t AddTestPerson(
    Transaction& transaction, TestDatabaseUtil& testDb, std::string_view email) {
    People people(testDb.GetDatabaseHelper());
    return people.AddPerson(transaction, email, "First", "Last", "hash");
}

std::string Column(const KeyValueTable& row, std::string_view column) {
    return row.at(std::string(column));
}

TEST(PersonExternalLoginsTest, AddLinkStoresTheLinkAndFindBySubjectReadsIt) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ExternalLoginsAdd", [&](Transaction& transaction) {
        PersonExternalLogins logins(testDb.GetDatabaseHelper());
        int64_t personId = AddTestPerson(transaction, testDb, "add@example.com");

        int64_t id = logins.AddLink(
            transaction, personId, DbSchema::kExternalProviderGoogle,
            "google-sub-1", "add@example.com");
        EXPECT_GT(id, 0);

        KeyValueTable row = logins.FindBySubject(
            transaction, DbSchema::kExternalProviderGoogle, "google-sub-1");
        ASSERT_FALSE(row.empty());
        EXPECT_EQ(Column(row, DbSchema::kPersonExternalLoginsId), std::to_string(id));
        EXPECT_EQ(Column(row, DbSchema::kPersonExternalLoginsPersonId),
                  std::to_string(personId));
        EXPECT_EQ(Column(row, DbSchema::kPersonExternalLoginsEmail), "add@example.com");
        EXPECT_FALSE(Column(row, DbSchema::kPersonExternalLoginsLinkedUs).empty());
    });
}

TEST(PersonExternalLoginsTest, FindBySubjectIsPerProvider) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ExternalLoginsPerProvider", [&](Transaction& transaction) {
        PersonExternalLogins logins(testDb.GetDatabaseHelper());
        int64_t personId = AddTestPerson(transaction, testDb, "provider@example.com");
        logins.AddLink(
            transaction, personId, DbSchema::kExternalProviderGoogle,
            "shared-subject", "provider@example.com");

        EXPECT_FALSE(logins.FindBySubject(
            transaction, DbSchema::kExternalProviderGoogle, "shared-subject").empty());
        EXPECT_TRUE(logins.FindBySubject(
            transaction, DbSchema::kExternalProviderMicrosoft, "shared-subject").empty());
        EXPECT_TRUE(logins.FindBySubject(
            transaction, DbSchema::kExternalProviderGoogle, "another").empty());
    });
}

TEST(PersonExternalLoginsTest, AProviderAccountCanNotLinkToTwoPeople) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ExternalLoginsUnique", [&](Transaction& transaction) {
        PersonExternalLogins logins(testDb.GetDatabaseHelper());
        int64_t first = AddTestPerson(transaction, testDb, "first@example.com");
        int64_t second = AddTestPerson(transaction, testDb, "second@example.com");
        logins.AddLink(
            transaction, first, DbSchema::kExternalProviderGoogle, "same-sub", "a@example.com");

        EXPECT_ANY_THROW(logins.AddLink(
            transaction, second, DbSchema::kExternalProviderGoogle, "same-sub", "b@example.com"));
    });
}

TEST(PersonExternalLoginsTest, ListAndCountForPersonCountOnlyThatPerson) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ExternalLoginsList", [&](Transaction& transaction) {
        PersonExternalLogins logins(testDb.GetDatabaseHelper());
        int64_t mine = AddTestPerson(transaction, testDb, "mine@example.com");
        int64_t other = AddTestPerson(transaction, testDb, "other@example.com");
        logins.AddLink(transaction, mine, DbSchema::kExternalProviderGoogle, "g1", "mine@example.com");
        logins.AddLink(transaction, mine, DbSchema::kExternalProviderMicrosoft, "m1", "mine@example.com");
        logins.AddLink(transaction, other, DbSchema::kExternalProviderGoogle, "g2", "other@example.com");

        KeyValueTableArray rows = logins.ListForPerson(transaction, mine);
        ASSERT_EQ(rows.size(), 2u);
        EXPECT_EQ(Column(rows[0], DbSchema::kPersonExternalLoginsProvider), "google");
        EXPECT_EQ(Column(rows[1], DbSchema::kPersonExternalLoginsProvider), "microsoft");
        EXPECT_EQ(logins.CountForPerson(transaction, mine), 2);
        EXPECT_EQ(logins.CountForPerson(transaction, other), 1);
    });
}

TEST(PersonExternalLoginsTest, RecordUseKeepsTheLatestAddress) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ExternalLoginsUse", [&](Transaction& transaction) {
        PersonExternalLogins logins(testDb.GetDatabaseHelper());
        int64_t personId = AddTestPerson(transaction, testDb, "use@example.com");
        int64_t id = logins.AddLink(
            transaction, personId, DbSchema::kExternalProviderGoogle, "g", "old@example.com");

        logins.RecordUse(transaction, id, "new@example.com");

        KeyValueTable row = logins.FindBySubject(
            transaction, DbSchema::kExternalProviderGoogle, "g");
        EXPECT_EQ(Column(row, DbSchema::kPersonExternalLoginsEmail), "new@example.com");
    });
}

TEST(PersonExternalLoginsTest, RemoveForPersonRemovesOnlyTheOwnersLink) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ExternalLoginsRemove", [&](Transaction& transaction) {
        PersonExternalLogins logins(testDb.GetDatabaseHelper());
        int64_t owner = AddTestPerson(transaction, testDb, "owner@example.com");
        int64_t stranger = AddTestPerson(transaction, testDb, "stranger@example.com");
        int64_t id = logins.AddLink(
            transaction, owner, DbSchema::kExternalProviderGoogle, "g", "owner@example.com");

        EXPECT_FALSE(logins.RemoveForPerson(transaction, stranger, id));
        EXPECT_EQ(logins.CountForPerson(transaction, owner), 1);

        EXPECT_TRUE(logins.RemoveForPerson(transaction, owner, id));
        EXPECT_EQ(logins.CountForPerson(transaction, owner), 0);
        EXPECT_FALSE(logins.RemoveForPerson(transaction, owner, id));
    });
}

TEST(PersonExternalLoginsTest, RemoveAllForPersonRemovesEveryLinkOfThatPersonOnly) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ExternalLoginsRemoveAll", [&](Transaction& transaction) {
        PersonExternalLogins logins(testDb.GetDatabaseHelper());
        int64_t mine = AddTestPerson(transaction, testDb, "mine@example.com");
        int64_t other = AddTestPerson(transaction, testDb, "other@example.com");
        logins.AddLink(transaction, mine, DbSchema::kExternalProviderGoogle, "g1", "mine@example.com");
        logins.AddLink(transaction, mine, DbSchema::kExternalProviderMicrosoft, "m1", "mine@example.com");
        logins.AddLink(transaction, other, DbSchema::kExternalProviderGoogle, "g2", "other@example.com");

        EXPECT_EQ(logins.RemoveAllForPerson(transaction, mine), 2);

        EXPECT_TRUE(logins.ListForPerson(transaction, mine).empty());
        EXPECT_EQ(logins.CountForPerson(transaction, other), 1);
        EXPECT_EQ(logins.RemoveAllForPerson(transaction, mine), 0);
    });
}

TEST(PersonExternalLoginsTest, DeletingThePersonDeletesTheirLinks) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ExternalLoginsCascade", [&](Transaction& transaction) {
        PersonExternalLogins logins(testDb.GetDatabaseHelper());
        People people(testDb.GetDatabaseHelper());
        int64_t personId = AddTestPerson(transaction, testDb, "gone@example.com");
        logins.AddLink(
            transaction, personId, DbSchema::kExternalProviderGoogle, "gone", "gone@example.com");

        people.DeletePerson(transaction, personId);

        EXPECT_TRUE(logins.FindBySubject(
            transaction, DbSchema::kExternalProviderGoogle, "gone").empty());
    });
}

}  // namespace
}  // namespace TableHelpers
