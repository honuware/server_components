#include "business_logic/console/operator_code_check.h"

#include <cctype>
#include <functional>
#include <memory>
#include <set>
#include <string>

#include <gtest/gtest.h>

#include "business_logic/console/authenticator_code.h"
#include "test/src/util/apart_transaction_provider.h"
#include "test/src/util/control_tables.h"
#include "test/src/util/database_test_helper.h"
#include "test/src/util/test_clock.h"
#include "util/clock.h"

namespace Console {
namespace {

using Outcome = OperatorCodeCheck::Outcome;
constexpr int64_t kStart = 1'790'000'000'000'000;   // 2026-09-21
constexpr int64_t kMinute = 60'000'000;
constexpr int64_t kPerson = 41;

struct Desk {
    Desk(Transaction& transaction, TestDatabaseUtil& testDb)
        : txn(transaction),
          control{testDb.GetDatabaseHelper(),
              std::make_shared<ApartTransactionProvider>(transaction),
              std::make_shared<Secrets::SecretsAtRest>(Blob(32, std::byte{3}))},
          codes(control, std::chrono::hours(12)) {
        CreateConsoleTables(transaction);
    }
    // The code shown `steps` from the test's now.
    std::string Code(int steps = 0) const {
        return AuthenticatorCode(key, StepAt(Util::NowUs()) + steps);
    }
    std::vector<std::string> SetUp(const std::string& session = "session") {
        key = FromBase32(codes.Start(kPerson, "op@example.com", "Platform")->key).value();
        const auto answer = codes.Confirm(kPerson, session, Code(-1));
        EXPECT_EQ(answer.outcome, Outcome::Right);
        return answer.recoveryCodes;
    }

    Transaction& txn;
    Tenancy::ControlAccess control;
    OperatorCodeCheck codes;
    std::string key;
};

void WithDesk(const char* name, const std::function<void(Desk&)>& test) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction(name, [&](Transaction& transaction) {
        ScopedTestClock clock(transaction, kStart);
        Desk desk(transaction, testDb);
        test(desk);
    });
}

TEST(OperatorCodeCheckTest, TheHoursItStaysOpenComeFromTheEnvironment) {
    const auto read = [](std::optional<std::string> value) {
        return ReadConsoleCodeTime([=](std::string_view name) {
            EXPECT_EQ(name, "HONUWARE_CONSOLE_CODE_HOURS");
            return value;
        }).count();
    };
    EXPECT_EQ(read(std::nullopt), 12);
    EXPECT_EQ(read("1"), 1);
    EXPECT_EQ(read("168"), 168);
    for (const char* bad : {"", "0", "169", "-1", "4h", "99999"}) EXPECT_EQ(read(bad), 12) << bad;
}

TEST(OperatorCodeCheckTest, SettingUpGivesTenRecoveryCodesAndOpensThisSession) {
    WithDesk("OperatorSetUp", [](Desk& desk) {
        EXPECT_FALSE(desk.codes.GetStatus(kPerson, "session").setUp);
        EXPECT_EQ(desk.codes.Check(kPerson, "session", "123456").outcome, Outcome::NotSetUp);

        const auto setup = desk.codes.Start(kPerson, "op@example.com", "Platform");
        ASSERT_TRUE(setup);
        desk.key = FromBase32(setup->key).value();
        EXPECT_EQ(desk.key.size(), 20u);
        EXPECT_NE(setup->address.find(setup->key), std::string::npos);
        EXPECT_FALSE(desk.codes.IsOpen(kPerson, "session"));
        EXPECT_EQ(desk.codes.Check(kPerson, "session", desk.Code()).outcome, Outcome::NotSetUp)
            << "a key nobody confirmed opens nothing";

        const auto answer = desk.codes.Confirm(kPerson, "session", desk.Code());
        ASSERT_EQ(answer.outcome, Outcome::Right);
        EXPECT_EQ(std::set<std::string>(answer.recoveryCodes.begin(), answer.recoveryCodes.end())
                      .size(), 10u);
        EXPECT_NEAR(static_cast<double>(answer.openUntilUs),
            static_cast<double>(kStart + 12 * 60 * kMinute), 60e6);
        const auto status = desk.codes.GetStatus(kPerson, "session");
        EXPECT_TRUE(status.setUp);
        EXPECT_EQ(status.recoveryCodesLeft, 10);
        EXPECT_EQ(status.openUntilUs, answer.openUntilUs);

        // Nobody puts another key in its place from the web.
        EXPECT_FALSE(desk.codes.Start(kPerson, "op@example.com", "Platform"));
        EXPECT_EQ(desk.codes.Confirm(kPerson, "session", desk.Code(1)).outcome,
            Outcome::AlreadySetUp);

        // The control database holds neither the key nor a recovery code.
        const std::string row = desk.txn.RunSqlStatementReturningOneValue(
            "SELECT o::text FROM operator_codes o");
        EXPECT_EQ(row.find(setup->key), std::string::npos);
        EXPECT_EQ(row.find(answer.recoveryCodes[0]), std::string::npos);
        EXPECT_EQ(desk.txn.RunSqlStatementReturningOneValue(
            "SELECT COUNT(*) FROM operator_sessions s WHERE s::text LIKE '%,session,%'"), "0");
    });
}

TEST(OperatorCodeCheckTest, OnlyTheSessionAndPersonThatTypedItAreOpen) {
    WithDesk("OperatorSession", [](Desk& desk) {
        desk.SetUp("one");
        EXPECT_TRUE(desk.codes.IsOpen(kPerson, "one"));
        EXPECT_FALSE(desk.codes.IsOpen(kPerson, "two"));
        EXPECT_FALSE(desk.codes.IsOpen(kPerson + 1, "one"));
        EXPECT_FALSE(desk.codes.IsOpen(kPerson, ""));
        EXPECT_EQ(desk.codes.Check(kPerson, "two", desk.Code()).outcome, Outcome::Right);
        EXPECT_TRUE(desk.codes.IsOpen(kPerson, "two"));
    });
}

TEST(OperatorCodeCheckTest, ACodeWorksOnce) {
    WithDesk("OperatorOnce", [](Desk& desk) {
        desk.SetUp();   // with the code before this one
        EXPECT_EQ(desk.codes.Check(kPerson, "b", desk.Code(-1)).outcome, Outcome::Wrong);
        const std::string code = desk.Code();
        EXPECT_EQ(desk.codes.Check(kPerson, "b", code).outcome, Outcome::Right);
        EXPECT_EQ(desk.codes.Check(kPerson, "c", code).outcome, Outcome::Wrong);
        EXPECT_FALSE(desk.codes.IsOpen(kPerson, "c"));
    });
}

TEST(OperatorCodeCheckTest, FiveWrongLockForFifteenMinutes) {
    WithDesk("OperatorLock", [](Desk& desk) {
        const auto recovery = desk.SetUp();
        for (int i = 0; i < 4; ++i) {
            EXPECT_EQ(desk.codes.Check(kPerson, "b", "wrong").outcome, Outcome::Wrong) << i;
        }
        const auto fifth = desk.codes.Check(kPerson, "b", "");
        EXPECT_EQ(fifth.outcome, Outcome::Locked);
        ASSERT_TRUE(fifth.lockedUntilUs);
        EXPECT_EQ(desk.codes.GetStatus(kPerson, "b").lockedUntilUs, fifth.lockedUntilUs);
        // Neither a right code nor a recovery code gets round it.
        EXPECT_EQ(desk.codes.Check(kPerson, "b", desk.Code()).outcome, Outcome::Locked);
        EXPECT_EQ(desk.codes.Check(kPerson, "b", recovery[0]).outcome, Outcome::Locked);

        {
            ScopedTestClock later(desk.txn, kStart + 14 * kMinute);
            EXPECT_EQ(desk.codes.Check(kPerson, "b", desk.Code()).outcome, Outcome::Locked);
        }
        ScopedTestClock later(desk.txn, kStart + 16 * kMinute);
        EXPECT_EQ(desk.codes.Check(kPerson, "b", "wrong").outcome, Outcome::Wrong)
            << "the count starts again";
        EXPECT_EQ(desk.codes.Check(kPerson, "b", desk.Code()).outcome, Outcome::Right);
    });
}

TEST(OperatorCodeCheckTest, ARightCodeClearsTheCountAndSettingUpLocksToo) {
    WithDesk("OperatorCount", [](Desk& desk) {
        desk.SetUp();
        for (int i = 0; i < 4; ++i) desk.codes.Check(kPerson, "b", "000");
        EXPECT_EQ(desk.codes.Check(kPerson, "b", desk.Code()).outcome, Outcome::Right);
        EXPECT_EQ(desk.codes.Check(kPerson, "b", "000").outcome, Outcome::Wrong);

        ASSERT_TRUE(desk.codes.Start(kPerson + 1, "two@example.com", "Platform"));
        for (int i = 0; i < 5; ++i) desk.codes.Confirm(kPerson + 1, "s", "000");
        ASSERT_TRUE(desk.codes.Start(kPerson + 1, "two@example.com", "Platform"));
        EXPECT_EQ(desk.codes.Confirm(kPerson + 1, "s", "000").outcome, Outcome::Locked)
            << "a new key doesn't lift the lock";
    });
}

TEST(OperatorCodeCheckTest, TheConsoleClosesAfterItsHours) {
    WithDesk("OperatorHours", [](Desk& desk) {
        desk.SetUp();
        {
            ScopedTestClock later(desk.txn, kStart + (12 * 60 - 1) * kMinute);
            EXPECT_TRUE(desk.codes.IsOpen(kPerson, "session"));
        }
        ScopedTestClock later(desk.txn, kStart + (12 * 60 + 1) * kMinute);
        EXPECT_FALSE(desk.codes.IsOpen(kPerson, "session"));
        EXPECT_FALSE(desk.codes.GetStatus(kPerson, "session").openUntilUs);
    });
}

TEST(OperatorCodeCheckTest, ARecoveryCodeWorksOnceHoweverItsTypedAndNewOnesReplaceThem) {
    WithDesk("OperatorRecovery", [](Desk& desk) {
        EXPECT_FALSE(desk.codes.NewRecoveryCodes(kPerson));
        const auto recovery = desk.SetUp();
        std::string typed;
        for (const char c : recovery[3]) {
            if (c != '-') typed += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        EXPECT_EQ(desk.codes.Check(kPerson, "b", typed).outcome, Outcome::Right);
        EXPECT_EQ(desk.codes.Check(kPerson, "c", recovery[3]).outcome, Outcome::Wrong);
        EXPECT_EQ(desk.codes.GetStatus(kPerson, "b").recoveryCodesLeft, 9);

        const auto fresh = desk.codes.NewRecoveryCodes(kPerson);
        ASSERT_TRUE(fresh);
        EXPECT_EQ(fresh->size(), 10u);
        EXPECT_EQ(desk.codes.Check(kPerson, "c", recovery[4]).outcome, Outcome::Wrong);
        EXPECT_EQ(desk.codes.Check(kPerson, "c", (*fresh)[4]).outcome, Outcome::Right);
    });
}

TEST(OperatorCodeCheckTest, TheCommandLineResetsSomeoneWhoLostEverything) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("OperatorReset", [&](Transaction& transaction) {
        Desk desk(transaction, testDb);
        const int64_t person =
            testDb.AddPerson(transaction, "lost@example.com", "Lost", "Phone", "h");
        const auto site = std::make_shared<ApartTransactionProvider>(transaction);
        const auto run = [&](const char* email) {
            return RunResetOperatorCode(desk.control, site, testDb.GetDatabaseHelper(), email);
        };
        EXPECT_FALSE(run("nobody@example.com").ok);
        EXPECT_FALSE(run("lost@example.com").ok) << "nothing to reset yet";

        const auto setup = desk.codes.Start(person, "lost@example.com", "Platform");
        desk.key = FromBase32(setup->key).value();
        ASSERT_EQ(desk.codes.Confirm(person, "s", desk.Code()).outcome, Outcome::Right);
        const ResetOperatorCodeResult result = run("Lost@Example.com");
        EXPECT_TRUE(result.ok) << result.message;
        EXPECT_FALSE(desk.codes.IsOpen(person, "s"));
        EXPECT_FALSE(desk.codes.GetStatus(person, "s").setUp);
        EXPECT_TRUE(desk.codes.Start(person, "lost@example.com", "Platform"));
        EXPECT_FALSE(desk.codes.Reset(person + 1000));
    });
}

TEST(OperatorCodeCheckTest, NeedsTheControlDatabaseAndItsKey) {
    TestDatabaseUtil testDb;
    EXPECT_THROW(OperatorCodeCheck({testDb.GetDatabaseHelper(), nullptr, nullptr}),
        std::invalid_argument);
}

}  // namespace
}  // namespace Console
