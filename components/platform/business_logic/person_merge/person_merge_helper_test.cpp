#include "business_logic/person_merge/person_merge_helper.h"

#include <set>
#include <string>
#include <tuple>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "business_logic/auth/person.h"
#include "db_schema/people.h"
#include "db_schema/person_external_logins.h"
#include "db_schema/person_merges.h"
#include "db_schema/role_assignments.h"
#include "sql_util/table_helpers/people.h"
#include "sql_util/table_helpers/person_external_logins.h"
#include "sql_util/table_helpers/person_merges.h"
#include "sql_util/table_helpers/role_assignments.h"
#include "sql_util/table_helpers/roles.h"
#include "test/src/util/database_test_helper.h"

// VAMP parity Phase 12. The tests build small tables of their own inside the
// test's transaction (they vanish with it), shaped like what an application
// has: a table with nothing special about it, a table unique per person and
// something else, one unique per person, and one with a default flag.
namespace PersonMerge {
namespace {

using ::testing::HasSubstr;

struct Fixture {
    int64_t kept = 0;
    int64_t duplicate = 0;
};

Fixture MakeTwoPeople(Transaction& transaction, TestDatabaseUtil& testDb) {
    TableHelpers::People people(testDb.GetDatabaseHelper());
    Fixture fixture;
    fixture.kept = people.AddPerson(transaction, "keep@example.com", "Kay", "Keeper", "hash-kept");
    fixture.duplicate = people.AddPerson(transaction, "dupe@example.com", "Dee", "Dupe", "hash-dupe");
    people.VerifyPersonEmail(transaction, "keep@example.com");
    people.VerifyPersonEmail(transaction, "dupe@example.com");
    return fixture;
}

void MakeTables(Transaction& transaction) {
    // Nothing special: rows just move.
    transaction.RunSqlStatement(
        "CREATE TABLE merge_test_bookings (id bigserial PRIMARY KEY, "
        "person_id bigint NOT NULL REFERENCES people(id), what text NOT NULL)");
    // Unique per person and one more thing, with a flag.
    transaction.RunSqlStatement(
        "CREATE TABLE merge_test_cards (id bigserial PRIMARY KEY, "
        "person_id bigint NOT NULL REFERENCES people(id), last_four text NOT NULL, "
        "is_default boolean NOT NULL DEFAULT false, UNIQUE (person_id, last_four))");
    // Unique per person alone.
    transaction.RunSqlStatement(
        "CREATE TABLE merge_test_profiles (id bigserial PRIMARY KEY, "
        "person_id bigint NOT NULL UNIQUE REFERENCES people(id), bio text NOT NULL)");
}

void AddBooking(Transaction& transaction, int64_t personId, const std::string& what) {
    transaction.RunSqlStatement(
        "INSERT INTO merge_test_bookings (person_id, what) VALUES ($1::bigint, $2)",
        std::to_string(personId), what);
}

void AddCard(Transaction& transaction, int64_t personId, const std::string& lastFour, bool isDefault) {
    transaction.RunSqlStatement(
        "INSERT INTO merge_test_cards (person_id, last_four, is_default) VALUES ($1::bigint, $2, $3::boolean)",
        std::to_string(personId), lastFour, isDefault ? "true" : "false");
}

int64_t CountRows(Transaction& transaction, const std::string& table, int64_t personId) {
    return std::stoll(transaction.RunSqlStatementReturningOneValue(
        "SELECT count(*) FROM " + table + " WHERE person_id = $1::bigint", std::to_string(personId)));
}

PersonMergeRules TestRules() {
    PersonMergeRules rules = PersonMergeRules::Framework();
    rules.MoveRowsKeepingKeptFlag("merge_test_cards", "is_default");
    return rules;
}

const TableChange* Find(const MergeResult& result, std::string_view table) {
    for (const TableChange& change : result.tables) {
        if (change.tableName == table) {
            return &change;
        }
    }
    return nullptr;
}

// Nothing in the database points at this person any more, through any column
// the catalog lists: the property the merge exists for.
void ExpectNothingPointsAt(Transaction& transaction, PersonMergeHelper& helper, int64_t personId) {
    for (const PersonColumn& column : helper.ListPersonColumns(transaction)) {
        EXPECT_EQ(
            std::stoll(transaction.RunSqlStatementReturningOneValue(
                "SELECT count(*) FROM \"" + column.tableName + "\" WHERE \"" + column.columnName +
                    "\" = $1::bigint",
                std::to_string(personId))),
            0)
            << column.tableName << "." << column.columnName;
    }
}

TEST(PersonMergeHelperTest, MergeMovesEveryRowOfATableWithNoRule) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeMovesRows", [&](Transaction& transaction) {
        MakeTables(transaction);
        Fixture people = MakeTwoPeople(transaction, testDb);
        AddBooking(transaction, people.duplicate, "yoga 9am");
        AddBooking(transaction, people.duplicate, "yoga 10am");
        AddBooking(transaction, people.kept, "yoga 8am");
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), TestRules());

        MergeResult result = helper.Merge(transaction, people.kept, people.duplicate, std::nullopt);

        ASSERT_TRUE(result.Ok()) << result.message;
        EXPECT_EQ(CountRows(transaction, "merge_test_bookings", people.kept), 3);
        EXPECT_EQ(CountRows(transaction, "merge_test_bookings", people.duplicate), 0);
        const TableChange* bookings = Find(result, "merge_test_bookings");
        ASSERT_NE(bookings, nullptr);
        EXPECT_EQ(bookings->moved, 2);
        EXPECT_EQ(bookings->deleted, 0);
        EXPECT_EQ(bookings->droppedAsDuplicate, 0);
        ExpectNothingPointsAt(transaction, helper, people.duplicate);
    });
}

// The merge the plan's Phase 12 describes, on seeded people, with tables shaped
// like an application's bookings, purchases, skills and saved cards: nothing is
// left pointing at the duplicate, and what the kept account already had stays
// its own.
TEST(PersonMergeHelperTest, ASeededMergeMovesBookingsPurchasesSkillsAndSavedCardsAndLeavesNothingBehind) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("SeededMerge", [&](Transaction& transaction) {
        transaction.RunSqlStatement(
            "CREATE TABLE seeded_bookings (id bigserial PRIMARY KEY, "
            "person_id bigint NOT NULL REFERENCES people(id), class_name text NOT NULL)");
        transaction.RunSqlStatement(
            "CREATE TABLE seeded_purchases (id bigserial PRIMARY KEY, "
            "person_id bigint NOT NULL REFERENCES people(id), product text NOT NULL, "
            "refunded_by bigint REFERENCES people(id))");
        transaction.RunSqlStatement(
            "CREATE TABLE seeded_skills (id bigserial PRIMARY KEY, "
            "person_id bigint NOT NULL REFERENCES people(id), skill text NOT NULL, "
            "UNIQUE (person_id, skill))");
        transaction.RunSqlStatement(
            "CREATE TABLE seeded_saved_cards (id bigserial PRIMARY KEY, "
            "person_id bigint NOT NULL REFERENCES people(id), last_four text NOT NULL, "
            "is_default boolean NOT NULL DEFAULT false, UNIQUE (person_id, last_four))");
        Fixture people = MakeTwoPeople(transaction, testDb);
        const std::string kept = std::to_string(people.kept);
        const std::string duplicate = std::to_string(people.duplicate);
        transaction.RunSqlStatement(
            "INSERT INTO seeded_bookings (person_id, class_name) VALUES "
            "($1::bigint, 'Flow'), ($1::bigint, 'Restore'), ($2::bigint, 'Flow')",
            duplicate, kept);
        // A purchase of the duplicate's, and one the kept account made that the
        // duplicate refunded: both columns point at a person.
        transaction.RunSqlStatement(
            "INSERT INTO seeded_purchases (person_id, product, refunded_by) VALUES "
            "($1::bigint, '10 pack', NULL), ($2::bigint, 'Drop-in', $1::bigint)",
            duplicate, kept);
        transaction.RunSqlStatement(
            "INSERT INTO seeded_skills (person_id, skill) VALUES "
            "($1::bigint, 'headstand'), ($1::bigint, 'crow'), ($2::bigint, 'crow')",
            duplicate, kept);
        transaction.RunSqlStatement(
            "INSERT INTO seeded_saved_cards (person_id, last_four, is_default) VALUES "
            "($1::bigint, '1111', true), ($2::bigint, '2222', true), ($2::bigint, '3333', false)",
            kept, duplicate);
        PersonMergeRules rules = PersonMergeRules::Framework();
        rules.MoveRowsKeepingKeptFlag("seeded_saved_cards", "is_default");
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), rules);

        MergeResult result = helper.Merge(transaction, people.kept, people.duplicate, std::nullopt);

        ASSERT_TRUE(result.Ok()) << result.message;
        auto count = [&](const std::string& sql) {
            return std::stoll(transaction.RunSqlStatementReturningOneValue(sql, kept));
        };
        EXPECT_EQ(count("SELECT count(*) FROM seeded_bookings WHERE person_id = $1::bigint"), 3);
        EXPECT_EQ(count("SELECT count(*) FROM seeded_purchases WHERE person_id = $1::bigint"), 2);
        EXPECT_EQ(count("SELECT count(*) FROM seeded_purchases WHERE refunded_by = $1::bigint"), 1);
        // The skill both had is one row, and the duplicate's other skill came over.
        EXPECT_EQ(count("SELECT count(*) FROM seeded_skills WHERE person_id = $1::bigint"), 2);
        // Three cards, and the kept account's own stays the default.
        EXPECT_EQ(count("SELECT count(*) FROM seeded_saved_cards WHERE person_id = $1::bigint"), 3);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                      "SELECT last_four FROM seeded_saved_cards WHERE person_id = $1::bigint AND is_default", kept),
                  "1111");
        ExpectNothingPointsAt(transaction, helper, people.duplicate);
    });
}

TEST(PersonMergeHelperTest, ARowTheKeptAccountAlreadyHasStaysTheKeptAccountsCopy) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeKeepsKeptCopy", [&](Transaction& transaction) {
        MakeTables(transaction);
        Fixture people = MakeTwoPeople(transaction, testDb);
        AddCard(transaction, people.kept, "1111", false);
        AddCard(transaction, people.duplicate, "1111", true);
        AddCard(transaction, people.duplicate, "2222", false);
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), PersonMergeRules::Framework());

        MergeResult result = helper.Merge(transaction, people.kept, people.duplicate, std::nullopt);

        ASSERT_TRUE(result.Ok()) << result.message;
        // The 1111 the duplicate had is the kept account's own and keeps its
        // flag (false): the duplicate's copy is gone, not merged over it.
        EXPECT_EQ(CountRows(transaction, "merge_test_cards", people.kept), 2);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                      "SELECT is_default::text FROM merge_test_cards WHERE person_id = $1::bigint AND last_four = '1111'",
                      std::to_string(people.kept)),
                  "false");
        const TableChange* cards = Find(result, "merge_test_cards");
        ASSERT_NE(cards, nullptr);
        EXPECT_EQ(cards->moved, 1);
        EXPECT_EQ(cards->droppedAsDuplicate, 1);
    });
}

TEST(PersonMergeHelperTest, ATableUniquePerPersonKeepsTheKeptAccountsRowOrTakesTheDuplicates) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeUniquePerPerson", [&](Transaction& transaction) {
        MakeTables(transaction);
        Fixture bothHave = MakeTwoPeople(transaction, testDb);
        TableHelpers::People people(testDb.GetDatabaseHelper());
        int64_t onlyDuplicateHas = people.AddPerson(transaction, "a@example.com", "A", "A", "h");
        int64_t anotherDuplicate = people.AddPerson(transaction, "b@example.com", "B", "B", "h");
        transaction.RunSqlStatement(
            "INSERT INTO merge_test_profiles (person_id, bio) VALUES ($1::bigint, 'kept bio'), "
            "($2::bigint, 'dupe bio'), ($3::bigint, 'other dupe bio')",
            std::to_string(bothHave.kept), std::to_string(bothHave.duplicate),
            std::to_string(onlyDuplicateHas));
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), TestRules());

        // Both have a profile: the kept account's stays.
        MergeResult first = helper.Merge(transaction, bothHave.kept, bothHave.duplicate, std::nullopt);
        ASSERT_TRUE(first.Ok()) << first.message;
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                      "SELECT bio FROM merge_test_profiles WHERE person_id = $1::bigint",
                      std::to_string(bothHave.kept)),
                  "kept bio");
        ASSERT_NE(Find(first, "merge_test_profiles"), nullptr);
        EXPECT_EQ(Find(first, "merge_test_profiles")->droppedAsDuplicate, 1);

        // Only the duplicate has one: it moves.
        MergeResult second = helper.Merge(transaction, anotherDuplicate, onlyDuplicateHas, std::nullopt);
        ASSERT_TRUE(second.Ok()) << second.message;
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                      "SELECT bio FROM merge_test_profiles WHERE person_id = $1::bigint",
                      std::to_string(anotherDuplicate)),
                  "other dupe bio");
        EXPECT_EQ(Find(second, "merge_test_profiles")->moved, 1);
    });
}

TEST(PersonMergeHelperTest, TheKeptAccountsDefaultCardStaysTheDefault) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeKeepsDefault", [&](Transaction& transaction) {
        MakeTables(transaction);
        Fixture people = MakeTwoPeople(transaction, testDb);
        AddCard(transaction, people.kept, "1111", true);
        AddCard(transaction, people.duplicate, "2222", true);
        AddCard(transaction, people.duplicate, "3333", false);
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), TestRules());

        MergeResult result = helper.Merge(transaction, people.kept, people.duplicate, std::nullopt);

        ASSERT_TRUE(result.Ok()) << result.message;
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                      "SELECT count(*) FROM merge_test_cards WHERE person_id = $1::bigint AND is_default",
                      std::to_string(people.kept)),
                  "1");
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                      "SELECT last_four FROM merge_test_cards WHERE person_id = $1::bigint AND is_default",
                      std::to_string(people.kept)),
                  "1111");
        EXPECT_EQ(CountRows(transaction, "merge_test_cards", people.kept), 3);
        EXPECT_EQ(Find(result, "merge_test_cards")->flagsCleared, 1);
    });
}

// A card has an owner (person_id) and someone who added it (added_by_person_id),
// both pointing at a person. The default flag is the owner's: the kept
// account's own default card says nothing about a card it only added for
// somebody else.
TEST(PersonMergeHelperTest, TheDefaultFlagIsKeptThroughTheOwnerColumnAlone) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeFlagOwner", [&](Transaction& transaction) {
        transaction.RunSqlStatement(
            "CREATE TABLE merge_test_added_cards (id bigserial PRIMARY KEY, "
            "person_id bigint NOT NULL REFERENCES people(id), "
            "added_by_person_id bigint NOT NULL REFERENCES people(id), "
            "is_default boolean NOT NULL DEFAULT false)");
        Fixture people = MakeTwoPeople(transaction, testDb);
        TableHelpers::People peopleTable(testDb.GetDatabaseHelper());
        const int64_t customer = peopleTable.AddPerson(
            transaction, "customer@example.com", "Cass", "Customer", "hash-customer");
        const int64_t otherCustomer = peopleTable.AddPerson(
            transaction, "other@example.com", "Otto", "Other", "hash-other");
        // The customer's default card, added by the duplicate; and another
        // customer's default card, added by the kept account.
        transaction.RunSqlStatement(
            "INSERT INTO merge_test_added_cards (person_id, added_by_person_id, is_default) VALUES "
            "($1::bigint, $2::bigint, true), ($3::bigint, $4::bigint, true)",
            std::to_string(customer), std::to_string(people.duplicate),
            std::to_string(otherCustomer), std::to_string(people.kept));
        PersonMergeRules rules = PersonMergeRules::Framework();
        rules.MoveRowsKeepingKeptFlag("merge_test_added_cards", "is_default");
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), rules);

        MergeResult preview = helper.Preview(transaction, people.kept, people.duplicate);
        MergeResult result = helper.Merge(transaction, people.kept, people.duplicate, std::nullopt);

        ASSERT_TRUE(preview.Ok()) << preview.message;
        ASSERT_TRUE(result.Ok()) << result.message;
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                      "SELECT count(*) FROM merge_test_added_cards WHERE is_default"),
                  "2");
        for (const MergeResult* each : { &preview, &result }) {
            for (const TableChange& change : each->tables) {
                EXPECT_EQ(change.flagsCleared, 0) << change.tableName << "." << change.columnName;
            }
        }
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                      "SELECT count(*) FROM merge_test_added_cards WHERE added_by_person_id = $1::bigint",
                      std::to_string(people.kept)),
                  "2");
    });
}

TEST(PersonMergeHelperTest, AFlagRuleWhoseOwnerColumnIsNotAPersonColumnStopsTheMerge) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeFlagOwnerMissing", [&](Transaction& transaction) {
        MakeTables(transaction);
        Fixture people = MakeTwoPeople(transaction, testDb);
        AddCard(transaction, people.kept, "1111", true);
        AddCard(transaction, people.duplicate, "2222", true);
        PersonMergeRules rules = PersonMergeRules::Framework();
        rules.MoveRowsKeepingKeptFlag("merge_test_cards", "is_default", "owner_id");
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), rules);

        MergeResult result = helper.Merge(transaction, people.kept, people.duplicate, std::nullopt);

        EXPECT_FALSE(result.Ok());
        EXPECT_EQ(result.problem, MergeProblem::TableNeedsARule);
        EXPECT_EQ(CountRows(transaction, "merge_test_cards", people.duplicate), 1);
    });
}

TEST(PersonMergeHelperTest, ARuleThatAddsUpKeepsTheSumOfARowBothHad) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeAddsUp", [&](Transaction& transaction) {
        transaction.RunSqlStatement(
            "CREATE TABLE merge_test_counts (id bigserial PRIMARY KEY, "
            "person_id bigint NOT NULL REFERENCES people(id), day bigint NOT NULL, kind text NOT NULL, "
            "sent bigint NOT NULL, UNIQUE (person_id, day, kind))");
        Fixture people = MakeTwoPeople(transaction, testDb);
        const int64_t other = TableHelpers::People(testDb.GetDatabaseHelper())
            .AddPerson(transaction, "other@example.com", "Oz", "Other", "hash-other");
        const auto add = [&](int64_t personId, int day, const std::string& kind, int sent) {
            transaction.RunSqlStatement(
                "INSERT INTO merge_test_counts (person_id, day, kind, sent) "
                "VALUES ($1::bigint, $2::bigint, $3, $4::bigint)",
                std::to_string(personId), std::to_string(day), kind, std::to_string(sent));
        };
        const auto counts = [&](int64_t personId) {
            return transaction.RunSqlStatementReturningOneValue(
                "SELECT string_agg(day || kind || '=' || sent, ' ' ORDER BY day, kind) "
                "FROM merge_test_counts WHERE person_id = $1::bigint", std::to_string(personId));
        };
        add(people.kept, 1, "a", 20);
        add(people.kept, 3, "a", 1);
        add(people.duplicate, 1, "a", 22);
        add(people.duplicate, 1, "b", 5);
        add(people.duplicate, 2, "a", 7);
        add(other, 1, "a", 100);
        PersonMergeRules rules = PersonMergeRules::Framework();
        rules.MoveRowsAddingUp("merge_test_counts", "sent");
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), rules);

        MergeResult preview = helper.Preview(transaction, people.kept, people.duplicate);
        EXPECT_EQ(counts(people.kept), "1a=20 3a=1") << "a preview changes nothing";
        MergeResult result = helper.Merge(transaction, people.kept, people.duplicate, std::nullopt);

        ASSERT_TRUE(result.Ok()) << result.message;
        EXPECT_EQ(counts(people.kept), "1a=42 1b=5 2a=7 3a=1");
        EXPECT_EQ(CountRows(transaction, "merge_test_counts", people.duplicate), 0);
        EXPECT_EQ(counts(other), "1a=100");
        for (const MergeResult* each : { &preview, &result }) {
            const TableChange* change = Find(*each, "merge_test_counts");
            ASSERT_NE(change, nullptr);
            EXPECT_EQ(change->moved, 2);
            EXPECT_EQ(change->droppedAsDuplicate, 1);
        }
    });
}

// With two, a row could clash with two of the kept account's and be added twice.
TEST(PersonMergeHelperTest, ARuleThatAddsUpOnATableWithTwoUniqueIndexesStopsTheMerge) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeAddsUpTwoIndexes", [&](Transaction& transaction) {
        transaction.RunSqlStatement(
            "CREATE TABLE merge_test_counts (id bigserial PRIMARY KEY, "
            "person_id bigint NOT NULL REFERENCES people(id), day bigint NOT NULL, "
            "place bigint NOT NULL, sent bigint NOT NULL, "
            "UNIQUE (person_id, day), UNIQUE (person_id, place))");
        Fixture people = MakeTwoPeople(transaction, testDb);
        PersonMergeRules rules = PersonMergeRules::Framework();
        rules.MoveRowsAddingUp("merge_test_counts", "sent");
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), rules);

        MergeResult result = helper.Merge(transaction, people.kept, people.duplicate, std::nullopt);

        EXPECT_EQ(result.problem, MergeProblem::TableNeedsARule);
        EXPECT_THAT(result.message, HasSubstr("merge_test_counts"));
    });
}

// A unique index that carries a column along (INCLUDE) is unique on its key
// columns alone: the duplicate's row is dropped whatever the carried column holds.
TEST(PersonMergeHelperTest, ACoveringUniqueIndexIsUniqueOnItsKeyColumnsAlone) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeCoveringIndex", [&](Transaction& transaction) {
        transaction.RunSqlStatement(
            "CREATE TABLE merge_test_notes (id bigserial PRIMARY KEY, "
            "person_id bigint NOT NULL REFERENCES people(id), note text NOT NULL)");
        transaction.RunSqlStatement(
            "CREATE UNIQUE INDEX merge_test_notes_person ON merge_test_notes (person_id) INCLUDE (note)");
        Fixture people = MakeTwoPeople(transaction, testDb);
        transaction.RunSqlStatement(
            "INSERT INTO merge_test_notes (person_id, note) VALUES ($1::bigint, 'kept note'), "
            "($2::bigint, 'duplicate note')",
            std::to_string(people.kept), std::to_string(people.duplicate));
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), PersonMergeRules::Framework());

        MergeResult preview = helper.Preview(transaction, people.kept, people.duplicate);
        MergeResult result = helper.Merge(transaction, people.kept, people.duplicate, std::nullopt);

        ASSERT_TRUE(preview.Ok()) << preview.message;
        ASSERT_TRUE(result.Ok()) << result.message;
        ASSERT_NE(Find(preview, "merge_test_notes"), nullptr);
        EXPECT_EQ(Find(preview, "merge_test_notes")->droppedAsDuplicate, 1);
        EXPECT_EQ(Find(result, "merge_test_notes")->droppedAsDuplicate, 1);
        EXPECT_EQ(CountRows(transaction, "merge_test_notes", people.kept), 1);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                      "SELECT note FROM merge_test_notes WHERE person_id = $1::bigint",
                      std::to_string(people.kept)),
                  "kept note");
    });
}

TEST(PersonMergeHelperTest, TheDuplicatesDefaultCardBecomesTheDefaultWhenTheKeptAccountHasNone) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeDefaultMoves", [&](Transaction& transaction) {
        MakeTables(transaction);
        Fixture people = MakeTwoPeople(transaction, testDb);
        AddCard(transaction, people.kept, "1111", false);
        AddCard(transaction, people.duplicate, "2222", true);
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), TestRules());

        MergeResult result = helper.Merge(transaction, people.kept, people.duplicate, std::nullopt);

        ASSERT_TRUE(result.Ok()) << result.message;
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                      "SELECT last_four FROM merge_test_cards WHERE person_id = $1::bigint AND is_default",
                      std::to_string(people.kept)),
                  "2222");
        EXPECT_EQ(Find(result, "merge_test_cards")->flagsCleared, 0);
    });
}

TEST(PersonMergeHelperTest, TheDuplicatesSessionsAndRememberedDevicesAreDeleted) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeDeletesSignIn", [&](Transaction& transaction) {
        Fixture people = MakeTwoPeople(transaction, testDb);
        for (int64_t person : { people.kept, people.duplicate }) {
            transaction.RunSqlStatement(
                "INSERT INTO sessions (person_id, expires_at) VALUES ($1::bigint, 0), ($1::bigint, 0)",
                std::to_string(person));
            transaction.RunSqlStatement(
                "INSERT INTO device_tokens (person_id, secret_hash, expires_at) VALUES ($1::bigint, $2, 0)",
                std::to_string(person), "secret-" + std::to_string(person));
        }
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), PersonMergeRules::Framework());

        MergeResult result = helper.Merge(transaction, people.kept, people.duplicate, std::nullopt);

        ASSERT_TRUE(result.Ok()) << result.message;
        // The duplicate's go; the kept account's own stay, and none moved over.
        EXPECT_EQ(CountRows(transaction, "sessions", people.duplicate), 0);
        EXPECT_EQ(CountRows(transaction, "sessions", people.kept), 2);
        EXPECT_EQ(CountRows(transaction, "device_tokens", people.duplicate), 0);
        EXPECT_EQ(CountRows(transaction, "device_tokens", people.kept), 1);
        ASSERT_NE(Find(result, "sessions"), nullptr);
        EXPECT_EQ(Find(result, "sessions")->deleted, 2);
        EXPECT_EQ(Find(result, "sessions")->moved, 0);
    });
}

TEST(PersonMergeHelperTest, TheDuplicatesGoogleAndMicrosoftLinksAreDeletedNotMoved) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeDeletesLinks", [&](Transaction& transaction) {
        Fixture people = MakeTwoPeople(transaction, testDb);
        TableHelpers::PersonExternalLogins logins(testDb.GetDatabaseHelper());
        logins.AddLink(transaction, people.duplicate, DbSchema::kExternalProviderGoogle,
                       "google-dupe", "dupe@example.com");
        logins.AddLink(transaction, people.duplicate, DbSchema::kExternalProviderMicrosoft,
                       "tenant.dupe", "dupe@example.com");
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), PersonMergeRules::Framework());

        MergeResult result = helper.Merge(transaction, people.kept, people.duplicate, std::nullopt);

        ASSERT_TRUE(result.Ok()) << result.message;
        EXPECT_EQ(logins.CountForPerson(transaction, people.kept), 0);
        EXPECT_EQ(logins.CountForPerson(transaction, people.duplicate), 0);
        const TableChange* change = Find(result, DbSchema::kPersonExternalLoginsTable);
        ASSERT_NE(change, nullptr);
        EXPECT_EQ(change->deleted, 2);
        EXPECT_EQ(change->moved, 0);
    });
}

TEST(PersonMergeHelperTest, TheKeptAccountsOwnGoogleAndMicrosoftLinksStay) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeKeepsKeptLinks", [&](Transaction& transaction) {
        Fixture people = MakeTwoPeople(transaction, testDb);
        TableHelpers::PersonExternalLogins logins(testDb.GetDatabaseHelper());
        logins.AddLink(transaction, people.kept, DbSchema::kExternalProviderMicrosoft,
                       "tenant.keep", "keep@example.com");
        logins.AddLink(transaction, people.duplicate, DbSchema::kExternalProviderMicrosoft,
                       "tenant.dupe", "dupe@example.com");
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), PersonMergeRules::Framework());

        MergeResult result = helper.Merge(transaction, people.kept, people.duplicate, std::nullopt);

        ASSERT_TRUE(result.Ok()) << result.message;
        KeyValueTableArray links = logins.ListForPerson(transaction, people.kept);
        ASSERT_EQ(links.size(), 1u);
        EXPECT_EQ(links[0].at(std::string(DbSchema::kPersonExternalLoginsSubject)), "tenant.keep");
        EXPECT_TRUE(logins.FindBySubject(
            transaction, DbSchema::kExternalProviderMicrosoft, "tenant.dupe").empty());
    });
}

TEST(PersonMergeHelperTest, RolesMoveAndARoleBothHadIsKeptOnce) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeRoles", [&](Transaction& transaction) {
        Fixture people = MakeTwoPeople(transaction, testDb);
        TableHelpers::Roles roles(testDb.GetDatabaseHelper());
        TableHelpers::RoleAssignments assignments(testDb.GetDatabaseHelper());
        int64_t shared = roles.AddRole(transaction, "merge_test_shared", "both have it");
        int64_t onlyDuplicate = roles.AddRole(transaction, "merge_test_only_duplicate", "just the duplicate");
        assignments.AddRoleAssignment(transaction, people.kept, shared);
        assignments.AddRoleAssignment(transaction, people.duplicate, shared);
        assignments.AddRoleAssignment(transaction, people.duplicate, onlyDuplicate);
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), PersonMergeRules::Framework());

        MergeResult result = helper.Merge(transaction, people.kept, people.duplicate, std::nullopt);

        ASSERT_TRUE(result.Ok()) << result.message;
        EXPECT_EQ(assignments.GetRoleAssignmentsForPerson(transaction, people.kept).size(), 2u);
        EXPECT_TRUE(assignments.GetRoleAssignmentsForPerson(transaction, people.duplicate).empty());
    });
}

TEST(PersonMergeHelperTest, TheDuplicateIsDeactivatedAndCannotSignInOrBeFoundByItsOldAddress) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeDeactivates", [&](Transaction& transaction) {
        TableHelpers::People people(testDb.GetDatabaseHelper());
        Auth::PersonHelper personHelper(testDb.GetDatabaseHelper());
        personHelper.CreateFullyValidatedUser(
            transaction, Auth::PersonInfo{ "keep@example.com", "Kay", "Keeper" }, "KeptPassword1!");
        personHelper.CreateFullyValidatedUser(
            transaction, Auth::PersonInfo{ "dupe@example.com", "Dee", "Dupe" }, "DupePassword1!");
        int64_t kept = std::stoll(people.LookupPersonByEmail(transaction, "keep@example.com")
                                      .at(std::string(DbSchema::kPeopleId)));
        int64_t duplicate = std::stoll(people.LookupPersonByEmail(transaction, "dupe@example.com")
                                           .at(std::string(DbSchema::kPeopleId)));
        ASSERT_TRUE(personHelper.VerifyPassword(transaction, "dupe@example.com", "DupePassword1!"));
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), PersonMergeRules::Framework());

        MergeResult result = helper.Merge(transaction, kept, duplicate, std::nullopt);

        ASSERT_TRUE(result.Ok()) << result.message;
        KeyValueTable row = people.GetPersonById(transaction, duplicate);
        EXPECT_EQ(row.at(std::string(DbSchema::kPeopleEmail)), "merged-" + std::to_string(duplicate) + "@merged.invalid");
        EXPECT_FALSE(personHelper.VerifyPassword(transaction, "dupe@example.com", "DupePassword1!"));
        EXPECT_FALSE(personHelper.VerifyPassword(transaction, MergedAwayEmail(duplicate), "DupePassword1!"));
        EXPECT_FALSE(personHelper.VerifyPassword(transaction, MergedAwayEmail(duplicate), "!"));
        // The kept account is as it was.
        EXPECT_TRUE(personHelper.VerifyPassword(transaction, "keep@example.com", "KeptPassword1!"));
        EXPECT_EQ(people.GetPersonById(transaction, kept).at(std::string(DbSchema::kPeopleEmail)),
                  "keep@example.com");
    });
}

TEST(PersonMergeHelperTest, TheMergeIsRecordedWithWhoAskedWhatWasMergedAndTheCounts) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeAudit", [&](Transaction& transaction) {
        MakeTables(transaction);
        Fixture people = MakeTwoPeople(transaction, testDb);
        TableHelpers::People peopleHelper(testDb.GetDatabaseHelper());
        int64_t admin = peopleHelper.AddPerson(transaction, "admin@example.com", "Ann", "Admin", "h");
        AddBooking(transaction, people.duplicate, "yoga 9am");
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), TestRules());

        MergeResult result = helper.Merge(transaction, people.kept, people.duplicate, admin);

        ASSERT_TRUE(result.Ok()) << result.message;
        KeyValueTable audit = TableHelpers::PersonMerges(testDb.GetDatabaseHelper())
                                  .GetMergeOfDuplicate(transaction, people.duplicate);
        ASSERT_FALSE(audit.empty());
        EXPECT_EQ(audit.at(std::string(DbSchema::kPersonMergesId)), std::to_string(result.mergeId));
        EXPECT_EQ(audit.at(std::string(DbSchema::kPersonMergesKeptPersonId)), std::to_string(people.kept));
        EXPECT_EQ(audit.at(std::string(DbSchema::kPersonMergesMergedByPersonId)), std::to_string(admin));
        EXPECT_EQ(audit.at(std::string(DbSchema::kPersonMergesDuplicateEmail)), "dupe@example.com");
        EXPECT_EQ(audit.at(std::string(DbSchema::kPersonMergesDuplicateFirstName)), "Dee");
        EXPECT_EQ(audit.at(std::string(DbSchema::kPersonMergesDuplicateLastName)), "Dupe");
        EXPECT_THAT(audit.at(std::string(DbSchema::kPersonMergesCountsJson)), HasSubstr("merge_test_bookings"));
        EXPECT_THAT(audit.at(std::string(DbSchema::kPersonMergesCountsJson)), HasSubstr("\"moved\":1"));
    });
}

TEST(PersonMergeHelperTest, PreviewReportsTheSameCountsAsTheMergeAndChangesNothing) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergePreview", [&](Transaction& transaction) {
        MakeTables(transaction);
        Fixture people = MakeTwoPeople(transaction, testDb);
        AddBooking(transaction, people.duplicate, "yoga 9am");
        AddBooking(transaction, people.duplicate, "yoga 10am");
        AddCard(transaction, people.kept, "1111", true);
        AddCard(transaction, people.duplicate, "1111", true);
        AddCard(transaction, people.duplicate, "2222", true);
        transaction.RunSqlStatement(
            "INSERT INTO sessions (person_id, expires_at) VALUES ($1::bigint, 0)", std::to_string(people.duplicate));
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), TestRules());

        MergeResult preview = helper.Preview(transaction, people.kept, people.duplicate);

        ASSERT_TRUE(preview.Ok()) << preview.message;
        EXPECT_EQ(preview.mergeId, 0);
        EXPECT_EQ(CountRows(transaction, "merge_test_bookings", people.duplicate), 2);
        EXPECT_EQ(CountRows(transaction, "merge_test_cards", people.duplicate), 2);
        EXPECT_EQ(CountRows(transaction, "sessions", people.duplicate), 1);
        EXPECT_TRUE(TableHelpers::PersonMerges(testDb.GetDatabaseHelper())
                        .GetMergeOfDuplicate(transaction, people.duplicate).empty());
        EXPECT_EQ(TableHelpers::People(testDb.GetDatabaseHelper())
                      .GetPersonById(transaction, people.duplicate).at(std::string(DbSchema::kPeopleEmail)),
                  "dupe@example.com");

        MergeResult merged = helper.Merge(transaction, people.kept, people.duplicate, std::nullopt);

        ASSERT_TRUE(merged.Ok()) << merged.message;
        ASSERT_EQ(preview.tables.size(), merged.tables.size());
        for (size_t i = 0; i < preview.tables.size(); ++i) {
            EXPECT_EQ(preview.tables[i].tableName, merged.tables[i].tableName);
            EXPECT_EQ(preview.tables[i].columnName, merged.tables[i].columnName);
            EXPECT_EQ(preview.tables[i].moved, merged.tables[i].moved) << preview.tables[i].tableName;
            EXPECT_EQ(preview.tables[i].deleted, merged.tables[i].deleted) << preview.tables[i].tableName;
            EXPECT_EQ(preview.tables[i].droppedAsDuplicate, merged.tables[i].droppedAsDuplicate)
                << preview.tables[i].tableName;
            EXPECT_EQ(preview.tables[i].flagsCleared, merged.tables[i].flagsCleared)
                << preview.tables[i].tableName;
        }
        EXPECT_EQ(preview.TotalMoved(), merged.TotalMoved());
        EXPECT_EQ(preview.TotalDeleted(), 1);
        EXPECT_EQ(preview.TotalDroppedAsDuplicate(), 1);
    });
}

TEST(PersonMergeHelperTest, TablesWithNothingOfTheDuplicatesAreLeftOutOfTheResult) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeLeavesOutEmpty", [&](Transaction& transaction) {
        MakeTables(transaction);
        Fixture people = MakeTwoPeople(transaction, testDb);
        AddBooking(transaction, people.duplicate, "yoga 9am");
        AddCard(transaction, people.kept, "1111", false);
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), TestRules());

        MergeResult result = helper.Preview(transaction, people.kept, people.duplicate);

        ASSERT_TRUE(result.Ok()) << result.message;
        ASSERT_EQ(result.tables.size(), 1u);
        EXPECT_EQ(result.tables[0].tableName, "merge_test_bookings");
        EXPECT_EQ(result.keptEmail, "keep@example.com");
        EXPECT_EQ(result.duplicateEmail, "dupe@example.com");
        EXPECT_EQ(result.duplicateFirstName, "Dee");
    });
}

TEST(PersonMergeHelperTest, TheSameAccountTwiceIsRefused) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeSame", [&](Transaction& transaction) {
        Fixture people = MakeTwoPeople(transaction, testDb);
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), PersonMergeRules::Framework());

        MergeResult result = helper.Merge(transaction, people.kept, people.kept, std::nullopt);

        EXPECT_EQ(result.problem, MergeProblem::SameAccount);
        EXPECT_FALSE(result.message.empty());
        EXPECT_TRUE(TableHelpers::PersonMerges(testDb.GetDatabaseHelper())
                        .GetMergesIntoKept(transaction, people.kept).empty());
    });
}

TEST(PersonMergeHelperTest, AnAccountThatDoesNotExistIsRefusedAndNothingChanges) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeMissing", [&](Transaction& transaction) {
        MakeTables(transaction);
        Fixture people = MakeTwoPeople(transaction, testDb);
        AddBooking(transaction, people.duplicate, "yoga 9am");
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), TestRules());

        EXPECT_EQ(helper.Merge(transaction, 987654321, people.duplicate, std::nullopt).problem,
                  MergeProblem::KeptPersonNotFound);
        EXPECT_EQ(helper.Merge(transaction, people.kept, 987654321, std::nullopt).problem,
                  MergeProblem::DuplicatePersonNotFound);
        EXPECT_EQ(helper.Preview(transaction, people.kept, 987654321).problem,
                  MergeProblem::DuplicatePersonNotFound);
        EXPECT_EQ(CountRows(transaction, "merge_test_bookings", people.duplicate), 1);
    });
}

TEST(PersonMergeHelperTest, AnAccountAlreadyMergedAwayCanNeitherBeKeptNorMergedAgain) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeTwice", [&](Transaction& transaction) {
        MakeTables(transaction);
        Fixture people = MakeTwoPeople(transaction, testDb);
        TableHelpers::People peopleHelper(testDb.GetDatabaseHelper());
        int64_t third = peopleHelper.AddPerson(transaction, "third@example.com", "Thi", "Rd", "h");
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), TestRules());
        ASSERT_TRUE(helper.Merge(transaction, people.kept, people.duplicate, std::nullopt).Ok());

        EXPECT_EQ(helper.Merge(transaction, third, people.duplicate, std::nullopt).problem,
                  MergeProblem::DuplicatePersonAlreadyMerged);
        EXPECT_EQ(helper.Merge(transaction, people.duplicate, third, std::nullopt).problem,
                  MergeProblem::KeptPersonAlreadyMerged);
        // The kept account can be merged away itself later, and what it holds
        // (the first duplicate's rows too) goes on to the next one.
        AddBooking(transaction, people.kept, "yoga 7am");
        ASSERT_TRUE(helper.Merge(transaction, third, people.kept, std::nullopt).Ok());
        EXPECT_EQ(CountRows(transaction, "merge_test_bookings", third), 1);
    });
}

TEST(PersonMergeHelperTest, APreviewOfATableWithADefaultFlagAndNoUniqueIndexOnThePersonCountsTheFlagsCleared) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PreviewFlagNoIndex", [&](Transaction& transaction) {
        // Nothing unique on person_id, so there is no clash to drop and the
        // preview's flag count needs only the duplicate's id.
        transaction.RunSqlStatement(
            "CREATE TABLE merge_test_loose_cards (id bigserial PRIMARY KEY, "
            "person_id bigint NOT NULL REFERENCES people(id), last_four text NOT NULL, "
            "is_default boolean NOT NULL DEFAULT false)");
        Fixture people = MakeTwoPeople(transaction, testDb);
        for (const auto& card : std::vector<std::tuple<int64_t, std::string, std::string>>{
                 { people.kept, "1111", "true" },
                 { people.duplicate, "1111", "true" },
                 { people.duplicate, "2222", "false" } }) {
            transaction.RunSqlStatement(
                "INSERT INTO merge_test_loose_cards (person_id, last_four, is_default) "
                "VALUES ($1::bigint, $2, $3::boolean)",
                std::to_string(std::get<0>(card)), std::get<1>(card), std::get<2>(card));
        }
        PersonMergeRules rules = PersonMergeRules::Framework();
        rules.MoveRowsKeepingKeptFlag("merge_test_loose_cards", "is_default");
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), rules);

        MergeResult preview = helper.Preview(transaction, people.kept, people.duplicate);
        MergeResult result = helper.Merge(transaction, people.kept, people.duplicate, std::nullopt);

        ASSERT_TRUE(preview.Ok()) << preview.message;
        ASSERT_TRUE(result.Ok()) << result.message;
        const TableChange* previewed = Find(preview, "merge_test_loose_cards");
        const TableChange* merged = Find(result, "merge_test_loose_cards");
        ASSERT_NE(previewed, nullptr);
        ASSERT_NE(merged, nullptr);
        EXPECT_EQ(previewed->moved, 2);
        EXPECT_EQ(previewed->droppedAsDuplicate, 0);
        EXPECT_EQ(previewed->flagsCleared, 1);
        EXPECT_EQ(merged->flagsCleared, previewed->flagsCleared);
        EXPECT_EQ(merged->moved, previewed->moved);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                      "SELECT count(*) FROM merge_test_loose_cards WHERE person_id = $1::bigint AND is_default",
                      std::to_string(people.kept)),
                  "1");
    });
}

TEST(PersonMergeHelperTest, ARowThatClashesUnderAConditionalUniqueIndexIsDroppedAndOnesOutsideItsConditionMove) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeConditionalIndex", [&](Transaction& transaction) {
        // Like skill_level_assignments: one active row per person and level.
        transaction.RunSqlStatement(
            "CREATE TABLE merge_test_skills (id bigserial PRIMARY KEY, "
            "person_id bigint NOT NULL REFERENCES people(id), level integer NOT NULL, "
            "removed_us bigint)");
        transaction.RunSqlStatement(
            "CREATE UNIQUE INDEX merge_test_skills_active ON merge_test_skills (person_id, level) "
            "WHERE removed_us IS NULL");
        Fixture people = MakeTwoPeople(transaction, testDb);
        auto addSkill = [&](int64_t personId, int level, bool removed) {
            transaction.RunSqlStatement(
                "INSERT INTO merge_test_skills (person_id, level, removed_us) "
                "VALUES ($1::bigint, $2::int, CASE WHEN $3::boolean THEN 5 END)",
                std::to_string(personId), std::to_string(level), removed ? "true" : "false");
        };
        addSkill(people.kept, 1, false);        // the kept account's active level 1
        addSkill(people.duplicate, 1, false);   // clashes with it: dropped
        addSkill(people.duplicate, 2, false);   // nothing to clash with: moves
        addSkill(people.duplicate, 1, true);    // removed, outside the condition: moves
        addSkill(people.kept, 3, true);         // kept's removed row doesn't count...
        addSkill(people.duplicate, 3, false);   // ...so this active one moves
        PersonMergeRules rules = PersonMergeRules::Framework();
        rules.MoveRows("merge_test_skills");
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), rules);

        MergeResult preview = helper.Preview(transaction, people.kept, people.duplicate);
        MergeResult result = helper.Merge(transaction, people.kept, people.duplicate, std::nullopt);

        ASSERT_TRUE(preview.Ok()) << preview.message;
        ASSERT_TRUE(result.Ok()) << result.message;
        ASSERT_NE(Find(preview, "merge_test_skills"), nullptr);
        ASSERT_NE(Find(result, "merge_test_skills"), nullptr);
        EXPECT_EQ(Find(preview, "merge_test_skills")->droppedAsDuplicate, 1);
        EXPECT_EQ(Find(preview, "merge_test_skills")->moved, 3);
        EXPECT_EQ(Find(result, "merge_test_skills")->droppedAsDuplicate, 1);
        EXPECT_EQ(Find(result, "merge_test_skills")->moved, 3);
        EXPECT_EQ(CountRows(transaction, "merge_test_skills", people.kept), 5);
        EXPECT_EQ(CountRows(transaction, "merge_test_skills", people.duplicate), 0);
    });
}

TEST(PersonMergeHelperTest, ConditionalUniqueIndexesOnThePersonAloneOrWithMoreColumnsEachKeepTheKeptAccountsRow) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeConditionalIndexes", [&](Transaction& transaction) {
        // Like staff_time_entries: one open clock-in per person.
        transaction.RunSqlStatement(
            "CREATE TABLE merge_test_clock_ins (id bigserial PRIMARY KEY, "
            "person_id bigint NOT NULL REFERENCES people(id), clock_out_us bigint)");
        transaction.RunSqlStatement(
            "CREATE UNIQUE INDEX merge_test_clock_ins_open ON merge_test_clock_ins (person_id) "
            "WHERE clock_out_us IS NULL");
        // Like signup_open_reminders: one pending reminder per person, slot and
        // day, where pending is two conditions.
        transaction.RunSqlStatement(
            "CREATE TABLE merge_test_reminders (id bigserial PRIMARY KEY, "
            "person_id bigint NOT NULL REFERENCES people(id), slot integer NOT NULL, "
            "day_us bigint NOT NULL, notified_us bigint, cancelled_us bigint)");
        transaction.RunSqlStatement(
            "CREATE UNIQUE INDEX merge_test_reminders_pending ON merge_test_reminders "
            "(person_id, slot, day_us) WHERE notified_us IS NULL AND cancelled_us IS NULL");
        Fixture people = MakeTwoPeople(transaction, testDb);
        const std::string kept = std::to_string(people.kept);
        const std::string duplicate = std::to_string(people.duplicate);
        transaction.RunSqlStatement(
            "INSERT INTO merge_test_clock_ins (person_id, clock_out_us) VALUES "
            "($1::bigint, NULL), ($2::bigint, NULL), ($2::bigint, 9)", kept, duplicate);
        transaction.RunSqlStatement(
            "INSERT INTO merge_test_reminders (person_id, slot, day_us, notified_us, cancelled_us) VALUES "
            "($1::bigint, 1, 10, NULL, NULL), "
            "($2::bigint, 1, 10, NULL, NULL), "   // clashes with the kept's pending one
            "($2::bigint, 1, 10, 7, NULL), "      // already sent: moves
            "($2::bigint, 1, 10, NULL, 7), "      // cancelled: moves
            "($2::bigint, 2, 10, NULL, NULL), "   // another slot: moves
            "($2::bigint, 1, 11, NULL, NULL)",    // another day: moves
            kept, duplicate);
        PersonMergeRules rules = PersonMergeRules::Framework();
        rules.MoveRows("merge_test_clock_ins");
        rules.MoveRows("merge_test_reminders");
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), rules);

        MergeResult preview = helper.Preview(transaction, people.kept, people.duplicate);
        MergeResult result = helper.Merge(transaction, people.kept, people.duplicate, std::nullopt);

        ASSERT_TRUE(preview.Ok()) << preview.message;
        ASSERT_TRUE(result.Ok()) << result.message;
        for (const MergeResult* outcome : { &preview, &result }) {
            ASSERT_NE(Find(*outcome, "merge_test_clock_ins"), nullptr);
            EXPECT_EQ(Find(*outcome, "merge_test_clock_ins")->droppedAsDuplicate, 1);
            EXPECT_EQ(Find(*outcome, "merge_test_clock_ins")->moved, 1);
            ASSERT_NE(Find(*outcome, "merge_test_reminders"), nullptr);
            EXPECT_EQ(Find(*outcome, "merge_test_reminders")->droppedAsDuplicate, 1);
            EXPECT_EQ(Find(*outcome, "merge_test_reminders")->moved, 4);
        }
        EXPECT_EQ(CountRows(transaction, "merge_test_clock_ins", people.kept), 2);
        EXPECT_EQ(CountRows(transaction, "merge_test_reminders", people.kept), 5);
    });
}

TEST(PersonMergeHelperTest, AConditionalUniqueIndexAndADefaultFlagTogetherPreviewAndMergeTheSame) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeConditionalAndFlag", [&](Transaction& transaction) {
        transaction.RunSqlStatement(
            "CREATE TABLE merge_test_live_cards (id bigserial PRIMARY KEY, "
            "person_id bigint NOT NULL REFERENCES people(id), last_four text NOT NULL, "
            "is_default boolean NOT NULL DEFAULT false, removed boolean NOT NULL DEFAULT false)");
        transaction.RunSqlStatement(
            "CREATE UNIQUE INDEX merge_test_live_cards_unique ON merge_test_live_cards (person_id, last_four) "
            "WHERE NOT removed");
        Fixture people = MakeTwoPeople(transaction, testDb);
        transaction.RunSqlStatement(
            "INSERT INTO merge_test_live_cards (person_id, last_four, is_default, removed) VALUES "
            "($1::bigint, '1111', true, false), "
            "($2::bigint, '1111', true, false), "    // the kept's copy stays, so this default is dropped
            "($2::bigint, '2222', true, false), "    // moves, and its default is cleared
            "($2::bigint, '1111', false, true)",     // removed: moves
            std::to_string(people.kept), std::to_string(people.duplicate));
        PersonMergeRules rules = PersonMergeRules::Framework();
        rules.MoveRowsKeepingKeptFlag("merge_test_live_cards", "is_default");
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), rules);

        MergeResult preview = helper.Preview(transaction, people.kept, people.duplicate);
        MergeResult result = helper.Merge(transaction, people.kept, people.duplicate, std::nullopt);

        ASSERT_TRUE(preview.Ok()) << preview.message;
        ASSERT_TRUE(result.Ok()) << result.message;
        const TableChange* previewed = Find(preview, "merge_test_live_cards");
        const TableChange* merged = Find(result, "merge_test_live_cards");
        ASSERT_NE(previewed, nullptr);
        ASSERT_NE(merged, nullptr);
        EXPECT_EQ(previewed->droppedAsDuplicate, 1);
        EXPECT_EQ(previewed->moved, 2);
        EXPECT_EQ(previewed->flagsCleared, 1);
        EXPECT_EQ(merged->droppedAsDuplicate, previewed->droppedAsDuplicate);
        EXPECT_EQ(merged->moved, previewed->moved);
        EXPECT_EQ(merged->flagsCleared, previewed->flagsCleared);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                      "SELECT count(*) FROM merge_test_live_cards WHERE person_id = $1::bigint AND is_default",
                      std::to_string(people.kept)),
                  "1");
    });
}

TEST(PersonMergeHelperTest, APartialUniqueIndexOnTheDefaultFlagDoesNotDropTheDuplicatesDefaultCard) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeIndexOnTheFlag", [&](Transaction& transaction) {
        transaction.RunSqlStatement(
            "CREATE TABLE merge_test_flag_cards (id bigserial PRIMARY KEY, "
            "person_id bigint NOT NULL REFERENCES people(id), last_four text NOT NULL, "
            "is_default boolean NOT NULL DEFAULT false)");
        transaction.RunSqlStatement(
            "CREATE UNIQUE INDEX merge_test_flag_cards_one_default ON merge_test_flag_cards (person_id) "
            "WHERE is_default");
        transaction.RunSqlStatement(
            "CREATE UNIQUE INDEX merge_test_flag_cards_default_card ON merge_test_flag_cards "
            "(person_id, last_four) WHERE is_default");
        Fixture people = MakeTwoPeople(transaction, testDb);
        transaction.RunSqlStatement(
            "INSERT INTO merge_test_flag_cards (person_id, last_four, is_default) VALUES "
            "($1::bigint, '1111', true), "
            "($2::bigint, '1111', true), "     // the same last four as the kept's default, but a different card once cleared
            "($2::bigint, '2222', false)",
            std::to_string(people.kept), std::to_string(people.duplicate));
        PersonMergeRules rules = PersonMergeRules::Framework();
        rules.MoveRowsKeepingKeptFlag("merge_test_flag_cards", "is_default");
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), rules);

        MergeResult preview = helper.Preview(transaction, people.kept, people.duplicate);
        MergeResult result = helper.Merge(transaction, people.kept, people.duplicate, std::nullopt);

        ASSERT_TRUE(preview.Ok()) << preview.message;
        ASSERT_TRUE(result.Ok()) << result.message;
        const TableChange* previewed = Find(preview, "merge_test_flag_cards");
        const TableChange* merged = Find(result, "merge_test_flag_cards");
        ASSERT_NE(previewed, nullptr);
        ASSERT_NE(merged, nullptr);
        EXPECT_EQ(previewed->droppedAsDuplicate, 0);
        EXPECT_EQ(previewed->moved, 2);
        EXPECT_EQ(previewed->flagsCleared, 1);
        EXPECT_EQ(merged->droppedAsDuplicate, 0);
        EXPECT_EQ(merged->moved, 2);
        EXPECT_EQ(merged->flagsCleared, 1);
        EXPECT_EQ(CountRows(transaction, "merge_test_flag_cards", people.kept), 3);
        EXPECT_EQ(transaction.RunSqlStatementReturningOneValue(
                      "SELECT count(*) FROM merge_test_flag_cards WHERE person_id = $1::bigint AND is_default",
                      std::to_string(people.kept)),
                  "1");
    });
}

TEST(PersonMergeHelperTest, AUniqueIndexOfExpressionsIsStillRefusedWithoutARule) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeExpressionIndex", [&](Transaction& transaction) {
        transaction.RunSqlStatement(
            "CREATE TABLE merge_test_handles (id bigserial PRIMARY KEY, "
            "person_id bigint NOT NULL REFERENCES people(id), handle text NOT NULL)");
        transaction.RunSqlStatement(
            "CREATE UNIQUE INDEX merge_test_handles_lower ON merge_test_handles (person_id, lower(handle))");
        Fixture people = MakeTwoPeople(transaction, testDb);
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), PersonMergeRules::Framework());

        MergeResult refused = helper.Preview(transaction, people.kept, people.duplicate);

        EXPECT_EQ(refused.problem, MergeProblem::TableNeedsARule);
        EXPECT_THAT(refused.message, HasSubstr("merge_test_handles"));
    });
}

TEST(PersonMergeHelperTest, ATableTheDefaultMoveCannotHandleStopsTheMergeBeforeAnythingChanges) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeNeedsRule", [&](Transaction& transaction) {
        MakeTables(transaction);
        // Unique only among the rows that aren't cancelled: two rows with the
        // same person and name may or may not clash.
        transaction.RunSqlStatement(
            "CREATE TABLE merge_test_passes (id bigserial PRIMARY KEY, "
            "person_id bigint NOT NULL REFERENCES people(id), name text NOT NULL, "
            "cancelled boolean NOT NULL DEFAULT false)");
        transaction.RunSqlStatement(
            "CREATE UNIQUE INDEX merge_test_passes_live ON merge_test_passes (person_id, name) WHERE NOT cancelled");
        Fixture people = MakeTwoPeople(transaction, testDb);
        AddBooking(transaction, people.duplicate, "yoga 9am");
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), TestRules());

        MergeResult refused = helper.Merge(transaction, people.kept, people.duplicate, std::nullopt);

        EXPECT_EQ(refused.problem, MergeProblem::TableNeedsARule);
        EXPECT_THAT(refused.message, HasSubstr("merge_test_passes"));
        EXPECT_EQ(CountRows(transaction, "merge_test_bookings", people.duplicate), 1);
        EXPECT_EQ(TableHelpers::People(testDb.GetDatabaseHelper())
                      .GetPersonById(transaction, people.duplicate).at(std::string(DbSchema::kPeopleEmail)),
                  "dupe@example.com");

        // A rule for it, even a plain move, says someone looked.
        PersonMergeRules rules = TestRules();
        rules.MoveRows("merge_test_passes");
        PersonMergeHelper withRule(testDb.GetDatabaseHelper(), rules);
        EXPECT_TRUE(withRule.Merge(transaction, people.kept, people.duplicate, std::nullopt).Ok());
    });
}

TEST(PersonMergeHelperTest, ListPersonColumnsFindsEveryTableThatPointsAtAPerson) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ListPersonColumns", [&](Transaction& transaction) {
        MakeTables(transaction);
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), TestRules());

        std::set<std::string> tables;
        for (const PersonColumn& column : helper.ListPersonColumns(transaction)) {
            EXPECT_TRUE(column.Covered()) << column.tableName << ": " << column.problem;
            tables.insert(column.tableName);
        }

        // The framework's own, and the ones this test made.
        for (const char* table : { "sessions", "device_tokens", "email_verifications",
                                   "password_reset_tokens", "role_assignments",
                                   "merge_test_bookings", "merge_test_cards", "merge_test_profiles" }) {
            EXPECT_EQ(tables.count(table), 1u) << table;
        }
        // The audit has no foreign keys, so a merge never moves its own record.
        EXPECT_EQ(tables.count("person_merges"), 0u);
    });
}

// The coverage test every application repeats with its own rules (VAMP parity
// 12.2): walk the schema, and fail on a table with a person foreign key that
// nothing handles, or a rule for a table that isn't there. This is the
// framework's own: with only the framework's rules, every framework table that
// points at a person is handled.
TEST(PersonMergeHelperTest, EveryFrameworkTableThatPointsAtAPersonIsCovered) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("FrameworkCoverage", [&](Transaction& transaction) {
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), PersonMergeRules::Framework());

        std::vector<PersonColumn> columns = helper.ListPersonColumns(transaction);

        EXPECT_FALSE(columns.empty());
        for (const PersonColumn& column : columns) {
            EXPECT_TRUE(column.Covered())
                << column.tableName << "." << column.columnName << ": " << column.problem;
        }
        EXPECT_THAT(helper.ListRulesWithoutATable(transaction), ::testing::IsEmpty());
    });
}

TEST(PersonMergeHelperTest, ListRulesWithoutATableNamesARuleForATableThatIsNotThere) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("StaleRules", [&](Transaction& transaction) {
        PersonMergeRules rules = PersonMergeRules::Framework();
        rules.MoveRows("a_table_that_was_renamed");
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), rules);

        EXPECT_THAT(helper.ListRulesWithoutATable(transaction),
                    ::testing::ElementsAre("a_table_that_was_renamed"));
    });
}

TEST(PersonMergeHelperTest, MergedAwayEmailIsOneThatCannotBeRegisteredOrMailed) {
    EXPECT_EQ(MergedAwayEmail(42), "merged-42@merged.invalid");
}

// ---- links between people, after-merge steps, people without a sign-in
// ---- (VAMP parity Phase 25)

// A guardian and their dependent, with a third column that points at a person.
// The table refuses a row that links a person to themselves, even for a moment.
void MakeGuardiansTable(Transaction& transaction) {
    transaction.RunSqlStatement(
        "CREATE TABLE merge_test_guardians (id bigserial PRIMARY KEY, "
        "guardian_person_id bigint NOT NULL REFERENCES people(id), "
        "dependent_person_id bigint NOT NULL REFERENCES people(id), "
        "invited_by_person_id bigint REFERENCES people(id), "
        "UNIQUE (guardian_person_id, dependent_person_id), "
        "CHECK (guardian_person_id <> dependent_person_id))");
}

void AddGuardian(
    Transaction& transaction, int64_t guardian, int64_t dependent,
    std::optional<int64_t> invitedBy = std::nullopt) {
    transaction.RunSqlStatement(
        "INSERT INTO merge_test_guardians "
        "(guardian_person_id, dependent_person_id, invited_by_person_id) "
        "VALUES ($1::bigint, $2::bigint, NULLIF($3, '')::bigint)",
        std::to_string(guardian), std::to_string(dependent),
        invitedBy ? std::to_string(*invitedBy) : std::string());
}

// Every link as "guardian>dependent<inviter", in order.
std::string Guardians(Transaction& transaction) {
    return transaction.RunSqlStatementReturningOneValue(
        "SELECT COALESCE(string_agg(guardian_person_id || '>' || dependent_person_id || '<' || "
        "COALESCE(invited_by_person_id::text, ''), ' ' "
        "ORDER BY guardian_person_id, dependent_person_id), '') FROM merge_test_guardians");
}

std::string Link(int64_t guardian, int64_t dependent, std::optional<int64_t> invitedBy = std::nullopt) {
    return std::to_string(guardian) + ">" + std::to_string(dependent) + "<" +
        (invitedBy ? std::to_string(*invitedBy) : "");
}

PersonMergeRules GuardianRules() {
    PersonMergeRules rules = PersonMergeRules::Framework();
    rules.MoveRowsDroppingSelfLinks(
        "merge_test_guardians", "guardian_person_id", "dependent_person_id");
    return rules;
}

TEST(PersonMergeHelperTest, ALinkBetweenTheTwoAccountsIsDeletedAndOneToAThirdPersonMoves) {
    for (bool duplicateIsTheGuardian : { true, false }) {
        TestDatabaseUtil testDb;
        testDb.RunInTransaction("MergeSelfLink", [&](Transaction& transaction) {
            MakeGuardiansTable(transaction);
            Fixture people = MakeTwoPeople(transaction, testDb);
            const int64_t third = TableHelpers::People(testDb.GetDatabaseHelper())
                                      .AddPerson(transaction, "third@example.com", "Thea", "Third", "h");
            // The self-link's third column is someone else: still a self-link.
            if (duplicateIsTheGuardian) {
                AddGuardian(transaction, people.duplicate, people.kept, third);
            } else {
                AddGuardian(transaction, people.kept, people.duplicate, third);
            }
            AddGuardian(transaction, people.duplicate, third);
            PersonMergeHelper helper(testDb.GetDatabaseHelper(), GuardianRules());

            MergeResult preview = helper.Preview(transaction, people.kept, people.duplicate);
            MergeResult result = helper.Merge(transaction, people.kept, people.duplicate, std::nullopt);

            ASSERT_TRUE(result.Ok()) << result.message;
            EXPECT_EQ(Guardians(transaction), Link(people.kept, third));
            for (const MergeResult* each : { &preview, &result }) {
                EXPECT_EQ(each->TotalDeleted(), 1);
                EXPECT_EQ(each->TotalMoved(), 1);
                EXPECT_EQ(each->TotalDroppedAsDuplicate(), 0);
            }
            EXPECT_EQ(CountsJson(preview), CountsJson(result));
            ExpectNothingPointsAt(transaction, helper, people.duplicate);
        });
    }
}

// Only the pair is compared: a row the kept account is in twice through the
// third column is an ordinary one.
TEST(PersonMergeHelperTest, AThirdColumnDoesNotMakeARowASelfLink) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeThirdColumn", [&](Transaction& transaction) {
        MakeGuardiansTable(transaction);
        Fixture people = MakeTwoPeople(transaction, testDb);
        const int64_t third = TableHelpers::People(testDb.GetDatabaseHelper())
                                  .AddPerson(transaction, "third@example.com", "Thea", "Third", "h");
        AddGuardian(transaction, people.kept, third, people.duplicate);
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), GuardianRules());

        MergeResult preview = helper.Preview(transaction, people.kept, people.duplicate);
        MergeResult result = helper.Merge(transaction, people.kept, people.duplicate, std::nullopt);

        ASSERT_TRUE(result.Ok()) << result.message;
        EXPECT_EQ(result.TotalDeleted(), 0);
        EXPECT_EQ(result.TotalMoved(), 1);
        EXPECT_EQ(CountsJson(preview), CountsJson(result));
        EXPECT_EQ(Guardians(transaction), Link(people.kept, third, people.kept));
    });
}

TEST(PersonMergeHelperTest, ALinkBothAccountsHaveIsKeptOnceUnderASelfLinkRule) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeSharedLink", [&](Transaction& transaction) {
        MakeGuardiansTable(transaction);
        Fixture people = MakeTwoPeople(transaction, testDb);
        const int64_t third = TableHelpers::People(testDb.GetDatabaseHelper())
                                  .AddPerson(transaction, "third@example.com", "Thea", "Third", "h");
        AddGuardian(transaction, people.kept, third);
        AddGuardian(transaction, people.duplicate, third);
        AddGuardian(transaction, people.kept, people.duplicate);
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), GuardianRules());

        MergeResult preview = helper.Preview(transaction, people.kept, people.duplicate);
        MergeResult result = helper.Merge(transaction, people.kept, people.duplicate, std::nullopt);

        ASSERT_TRUE(result.Ok()) << result.message;
        EXPECT_EQ(result.TotalDroppedAsDuplicate(), 1);
        EXPECT_EQ(result.TotalDeleted(), 1);
        EXPECT_EQ(result.TotalMoved(), 0);
        EXPECT_EQ(CountsJson(preview), CountsJson(result));
        EXPECT_EQ(Guardians(transaction), Link(people.kept, third));
    });
}

TEST(PersonMergeHelperTest, ASelfLinkRuleNamingAColumnThatIsNotAPersonsStopsTheMerge) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeSelfLinkBadRule", [&](Transaction& transaction) {
        MakeGuardiansTable(transaction);
        Fixture people = MakeTwoPeople(transaction, testDb);
        for (const auto& [first, second] : std::vector<std::pair<std::string, std::string>>{
                 { "guardian_person_id", "dependent_id" },
                 { "guardian_id", "dependent_person_id" },
                 { "guardian_person_id", "guardian_person_id" } }) {
            PersonMergeRules rules = PersonMergeRules::Framework();
            rules.MoveRowsDroppingSelfLinks("merge_test_guardians", first, second);
            PersonMergeHelper helper(testDb.GetDatabaseHelper(), rules);

            MergeResult result = helper.Merge(transaction, people.kept, people.duplicate, std::nullopt);

            EXPECT_EQ(result.problem, MergeProblem::TableNeedsARule) << first << " " << second;
            EXPECT_THAT(result.message, HasSubstr("merge_test_guardians"));
        }
    });
}

TEST(PersonMergeHelperTest, AnAfterMergeStepRunsOnceOnMergeAfterTheRowsMoveAndNeverOnPreview) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeAfterStep", [&](Transaction& transaction) {
        MakeTables(transaction);
        Fixture people = MakeTwoPeople(transaction, testDb);
        AddBooking(transaction, people.duplicate, "yoga 9am");
        int calls = 0;
        PersonMergeRules rules = TestRules();
        rules.AfterMerge([&](Transaction& tx, int64_t kept, int64_t duplicate) {
            ++calls;
            EXPECT_EQ(kept, people.kept);
            EXPECT_EQ(duplicate, people.duplicate);
            EXPECT_EQ(CountRows(tx, "merge_test_bookings", kept), 1);
            EXPECT_EQ(CountRows(tx, "merge_test_bookings", duplicate), 0);
            // Not deactivated yet: the step can still read the address.
            EXPECT_EQ(TableHelpers::People(testDb.GetDatabaseHelper())
                          .GetPersonById(tx, duplicate).at(std::string(DbSchema::kPeopleEmail)),
                      "dupe@example.com");
        });
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), rules);

        ASSERT_TRUE(helper.Preview(transaction, people.kept, people.duplicate).Ok());
        EXPECT_EQ(calls, 0);
        EXPECT_FALSE(helper.Merge(transaction, people.kept, people.kept, std::nullopt).Ok());
        EXPECT_EQ(calls, 0) << "a refused merge runs no step";
        ASSERT_TRUE(helper.Merge(transaction, people.kept, people.duplicate, std::nullopt).Ok());
        EXPECT_EQ(calls, 1);
    });
}

TEST(PersonMergeHelperTest, KeepingThePersonWithoutASignInOverAnAccountIsRefusedAndChangesNothing) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeKeepNoSignIn", [&](Transaction& transaction) {
        MakeTables(transaction);
        Fixture people = MakeTwoPeople(transaction, testDb);
        TableHelpers::People table(testDb.GetDatabaseHelper());
        const int64_t dependent = table.AddPersonWithoutSignIn(transaction, "Ava", "Williams");
        AddBooking(transaction, people.duplicate, "yoga 9am");
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), TestRules());

        for (const MergeResult& result : {
                 helper.Preview(transaction, dependent, people.duplicate),
                 helper.Merge(transaction, dependent, people.duplicate, std::nullopt) }) {
            EXPECT_EQ(result.problem, MergeProblem::KeptAccountCannotSignIn);
            EXPECT_EQ(result.message,
                      "The account to keep can't sign in. Keep the one that can, and merge the one "
                      "without a sign-in into it.");
        }

        EXPECT_EQ(CountRows(transaction, "merge_test_bookings", people.duplicate), 1);
        EXPECT_EQ(table.GetPersonById(transaction, people.duplicate)
                      .at(std::string(DbSchema::kPeopleEmail)), "dupe@example.com");
    });
}

TEST(PersonMergeHelperTest, APersonWithoutASignInMergesIntoAnAccountAndIntoAnotherLikeThem) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeNoSignIn", [&](Transaction& transaction) {
        MakeTables(transaction);
        Fixture people = MakeTwoPeople(transaction, testDb);
        TableHelpers::People table(testDb.GetDatabaseHelper());
        const int64_t first = table.AddPersonWithoutSignIn(transaction, "Ava", "Williams");
        const int64_t second = table.AddPersonWithoutSignIn(transaction, "Ava", "Williams");
        AddBooking(transaction, first, "yoga 9am");
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), TestRules());

        MergeResult alike = helper.Merge(transaction, second, first, std::nullopt);
        ASSERT_TRUE(alike.Ok()) << alike.message;
        MergeResult intoAccount = helper.Merge(transaction, people.kept, second, std::nullopt);
        ASSERT_TRUE(intoAccount.Ok()) << intoAccount.message;

        EXPECT_EQ(CountRows(transaction, "merge_test_bookings", people.kept), 1);
        EXPECT_EQ(table.GetPersonById(transaction, second).at(std::string(DbSchema::kPeopleEmail)),
                  MergedAwayEmail(second));
    });
}

TEST(PersonMergeHelperTest, ThePlatformsSupportPersonIsNeverMerged) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MergeSupport", [&](Transaction& transaction) {
        const Fixture people = MakeTwoPeople(transaction, testDb);
        const int64_t support =
            TableHelpers::People(testDb.GetDatabaseHelper()).EnsureSupportPerson(transaction);
        PersonMergeHelper helper(testDb.GetDatabaseHelper(), TestRules());
        EXPECT_FALSE(helper.Merge(transaction, people.kept, support, std::nullopt).Ok());
        EXPECT_FALSE(helper.Merge(transaction, support, people.kept, std::nullopt).Ok());
        EXPECT_TRUE(TableHelpers::People(testDb.GetDatabaseHelper())
                        .IsSupportPerson(transaction, support));
    });
}

}  // namespace
}  // namespace PersonMerge
