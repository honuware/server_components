#include "login_gate.h"

#include <gtest/gtest.h>

#include "db_schema/login_attempts.h"
#include "sql_util/table_helpers/login_attempts.h"
#include "test/src/util/database_test_helper.h"
#include "util/secrets/secret_keys.h"
#include "util/secrets/secrets_helper_test_util.h"

// Phase 5.2 of the security review.
//
// LoginGate has three entry points (login / verify / remember). The
// login path consults locked_until + per-email + per-IP; verify and
// remember are per-IP only.
//
// Each test uses a small (e.g. 3) threshold so we can exercise the
// "at threshold" boundary without inserting thousands of rows. The
// real production thresholds (10+) are handled by integration in
// person_test.cpp and verify_test.cpp.

namespace Auth {
namespace {

using ::TableHelpers::LoginAttempts;

// Insert N failed-login rows for (email, ip) under the requested
// kind. Uses the table helper so the rows look exactly like
// production rows, with attempted_at = now_us().
void InsertFailures(
    Transaction& tx,
    DatabaseHelper db,
    int n,
    std::string_view email,
    std::string_view ip,
    std::string_view kind = DbSchema::kLoginAttemptsKindLogin) {
    LoginAttempts attempts(db);
    for (int i = 0; i < n; ++i) {
        attempts.RecordAttempt(tx, email, ip, kind, /*success=*/false);
    }
}

// Add the secret values the gate reads. Caller picks tight
// thresholds so the test exercises the boundary.
void SeedLoginGateSecrets(
    Transaction& tx,
    Secrets::Test::SecretsHelperTestPtr secrets,
    int64_t emailThreshold,
    int64_t ipThreshold,
    int64_t windowMicros = 60LL * 1000000LL) {
    secrets->AddSecret(tx,
        Secrets::kAuthLoginMaxFailuresPerEmailPerWindow,
        std::to_string(emailThreshold));
    secrets->AddSecret(tx,
        Secrets::kAuthLoginMaxFailuresPerIpPerWindow,
        std::to_string(ipThreshold));
    secrets->AddSecret(tx,
        Secrets::kAuthLoginFailureWindowInMicros,
        std::to_string(windowMicros));
}

// ---------- CheckBeforeLogin ----------

TEST(LoginGateTest, AllowWhenNoFailures) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("AllowWhenNoFailures", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        SeedLoginGateSecrets(tx, secrets, 3, 5);

        LoginGate gate(testDb.GetDatabaseHelper());
        EXPECT_EQ(gate.CheckBeforeLogin(tx, secrets, "u@example.com", "1.1.1.1"),
                  LoginGateResult::Allow);
    });
}

TEST(LoginGateTest, RateLimitedEmailAtThreshold) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RateLimitedEmailAtThreshold", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        SeedLoginGateSecrets(tx, secrets, /*emailThreshold=*/3, /*ipThreshold=*/100);

        // Insert exactly threshold failures from a SINGLE email but
        // many IPs (so per-email trips first).
        for (int i = 0; i < 3; ++i) {
            InsertFailures(tx, testDb.GetDatabaseHelper(), 1,
                "victim@example.com",
                "10.0.0." + std::to_string(i));
        }

        LoginGate gate(testDb.GetDatabaseHelper());
        EXPECT_EQ(gate.CheckBeforeLogin(
                      tx, secrets, "victim@example.com", "203.0.113.7"),
                  LoginGateResult::RateLimitedEmail);
    });
}

TEST(LoginGateTest, RateLimitedIpAtThreshold) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RateLimitedIpAtThreshold", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        SeedLoginGateSecrets(tx, secrets, /*emailThreshold=*/100, /*ipThreshold=*/3);

        // 3 failures from one IP across many emails — the
        // attacker-spreading-across-emails case the per-IP cap
        // catches.
        for (int i = 0; i < 3; ++i) {
            InsertFailures(tx, testDb.GetDatabaseHelper(), 1,
                "v" + std::to_string(i) + "@example.com",
                "10.0.0.1");
        }

        LoginGate gate(testDb.GetDatabaseHelper());
        EXPECT_EQ(gate.CheckBeforeLogin(
                      tx, secrets, "fresh@example.com", "10.0.0.1"),
                  LoginGateResult::RateLimitedIp);
    });
}

TEST(LoginGateTest, EmailLimitTakesPrecedenceOverIpLimit) {
    // When both per-email AND per-IP would be RateLimited, the gate
    // returns Email (the design doc orders email before IP because
    // email is the more specific signal — telling the operator the
    // gate caught a credential stuffing vs a generic flood).
    TestDatabaseUtil testDb;
    testDb.RunInTransaction(
        "EmailLimitTakesPrecedenceOverIpLimit", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        SeedLoginGateSecrets(tx, secrets, /*emailThreshold=*/2, /*ipThreshold=*/2);

        InsertFailures(tx, testDb.GetDatabaseHelper(), 5,
            "victim@example.com", "10.0.0.1");

        LoginGate gate(testDb.GetDatabaseHelper());
        EXPECT_EQ(gate.CheckBeforeLogin(
                      tx, secrets, "victim@example.com", "10.0.0.1"),
                  LoginGateResult::RateLimitedEmail);
    });
}

TEST(LoginGateTest, AccountLockedTakesPrecedenceOverFailureCounts) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction(
        "AccountLockedTakesPrecedenceOverFailureCounts", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        SeedLoginGateSecrets(tx, secrets, 3, 5);

        // Create a person and lock them in the future. now_us() +
        // 1 hour should outlast any test.
        testDb.AddPerson(tx, "locked@example.com", "F", "L", "h");
        std::string nowUs = tx.RunSqlStatementReturningOneValue("SELECT now_us()");
        int64_t futureLockUntil = std::stoll(nowUs) + 3600LL * 1000000LL;
        tx.RunSqlStatement(
            "UPDATE people SET locked_until = $1 WHERE email = $2",
            std::to_string(futureLockUntil),
            std::string("locked@example.com"));

        // Even with no failures recorded, the gate returns AccountLocked.
        LoginGate gate(testDb.GetDatabaseHelper());
        EXPECT_EQ(gate.CheckBeforeLogin(
                      tx, secrets, "locked@example.com", "10.0.0.1"),
                  LoginGateResult::AccountLocked);
    });
}

TEST(LoginGateTest, ExpiredAccountLockoutIsIgnored) {
    // locked_until in the PAST means the lock has already lifted —
    // the gate must NOT count it as locked.
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ExpiredAccountLockoutIsIgnored", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        SeedLoginGateSecrets(tx, secrets, 3, 5);

        testDb.AddPerson(tx, "expired@example.com", "F", "L", "h");
        // 1 hour ago.
        std::string nowUs = tx.RunSqlStatementReturningOneValue("SELECT now_us()");
        int64_t pastLockUntil = std::stoll(nowUs) - 3600LL * 1000000LL;
        tx.RunSqlStatement(
            "UPDATE people SET locked_until = $1 WHERE email = $2",
            std::to_string(pastLockUntil),
            std::string("expired@example.com"));

        LoginGate gate(testDb.GetDatabaseHelper());
        EXPECT_EQ(gate.CheckBeforeLogin(
                      tx, secrets, "expired@example.com", "10.0.0.1"),
                  LoginGateResult::Allow);
    });
}

TEST(LoginGateTest, UnknownEmailFallsThroughToIpCheck) {
    // Must NOT short-circuit on the locked_until / per-email lookup
    // when the email doesn't match a row. An attacker spraying
    // login attempts at fake@example.com would otherwise bypass the
    // per-IP gate.
    TestDatabaseUtil testDb;
    testDb.RunInTransaction(
        "UnknownEmailFallsThroughToIpCheck", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        SeedLoginGateSecrets(tx, secrets, /*emailThreshold=*/100, /*ipThreshold=*/3);

        // 3 failures from one IP across DIFFERENT random emails.
        for (int i = 0; i < 3; ++i) {
            InsertFailures(tx, testDb.GetDatabaseHelper(), 1,
                "spray" + std::to_string(i) + "@example.com",
                "10.0.0.1");
        }

        LoginGate gate(testDb.GetDatabaseHelper());
        // Even the (never-before-seen) email gets the per-IP block.
        EXPECT_EQ(gate.CheckBeforeLogin(
                      tx, secrets, "totally-new@example.com", "10.0.0.1"),
                  LoginGateResult::RateLimitedIp);
    });
}

TEST(LoginGateTest, MissingSecretsFallBackToDefaults) {
    // No secrets seeded — the gate should fall back to its compiled
    // defaults, not throw. Defaults are loose enough that 1 failure
    // doesn't trip them.
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("MissingSecretsFallBackToDefaults", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        // Intentionally NO SeedLoginGateSecrets() call.

        InsertFailures(tx, testDb.GetDatabaseHelper(), 1,
            "u@example.com", "10.0.0.1");

        LoginGate gate(testDb.GetDatabaseHelper());
        EXPECT_EQ(gate.CheckBeforeLogin(
                      tx, secrets, "u@example.com", "10.0.0.1"),
                  LoginGateResult::Allow);
    });
}

TEST(LoginGateTest, EmptyIpSkipsPerIpCheck) {
    // When the IP plumbing can't determine a client IP (running
    // locally without a proxy), the gate must not false-positive.
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EmptyIpSkipsPerIpCheck", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        SeedLoginGateSecrets(tx, secrets, 100, 1);

        InsertFailures(tx, testDb.GetDatabaseHelper(), 5,
            "u@example.com", "10.0.0.1");

        LoginGate gate(testDb.GetDatabaseHelper());
        EXPECT_EQ(gate.CheckBeforeLogin(
                      tx, secrets, "u@example.com", /*ip=*/""),
                  LoginGateResult::Allow);
    });
}

// ---------- CheckBeforeCurrentPassword ----------

TEST(LoginGateTest, CurrentPasswordHasSignInsLimitsPerAccountAndPerIp) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("CurrentPasswordLimits", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        SeedLoginGateSecrets(tx, secrets, /*emailThreshold=*/2, /*ipThreshold=*/3);
        LoginGate gate(testDb.GetDatabaseHelper());
        auto fail = [&](int64_t personId) {
            InsertFailures(tx, testDb.GetDatabaseHelper(), 1, LoginGate::AccountKey(personId),
                "10.0.0.1", DbSchema::kLoginAttemptsKindCurrentPassword);
        };

        fail(1);
        EXPECT_EQ(gate.CheckBeforeCurrentPassword(tx, secrets, 1, "10.0.0.1"),
                  LoginGateResult::Allow);
        fail(1);
        EXPECT_EQ(gate.CheckBeforeCurrentPassword(tx, secrets, 1, "10.0.0.1"),
                  LoginGateResult::RateLimitedAccount);
        // Account 11 is not account 1.
        EXPECT_EQ(gate.CheckBeforeCurrentPassword(tx, secrets, 11, "10.0.0.1"),
                  LoginGateResult::Allow);
        fail(2);
        EXPECT_EQ(gate.CheckBeforeCurrentPassword(tx, secrets, 11, "10.0.0.1"),
                  LoginGateResult::RateLimitedIp);
        EXPECT_EQ(gate.CheckBeforeCurrentPassword(tx, secrets, 11, ""),
                  LoginGateResult::Allow);

        // Two minutes on, past the one-minute window.
        tx.RunSqlStatement(
            "UPDATE login_attempts SET attempted_at = attempted_at - 120000000");
        EXPECT_EQ(gate.CheckBeforeCurrentPassword(tx, secrets, 1, "10.0.0.1"),
                  LoginGateResult::Allow);
    });
}

TEST(LoginGateTest, CurrentPasswordsAndSignInsAreCountedApart) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("CurrentPasswordApart", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        SeedLoginGateSecrets(tx, secrets, 1, 1);
        LoginGate gate(testDb.GetDatabaseHelper());
        const int64_t personId = testDb.AddPerson(tx, "u@example.com", "F", "L", "h");

        InsertFailures(tx, testDb.GetDatabaseHelper(), 3, LoginGate::AccountKey(personId),
            "10.0.0.1", DbSchema::kLoginAttemptsKindCurrentPassword);
        EXPECT_EQ(gate.CheckBeforeLogin(tx, secrets, "u@example.com", "10.0.0.1"),
                  LoginGateResult::Allow);

        InsertFailures(tx, testDb.GetDatabaseHelper(), 3, "u@example.com", "10.0.0.2");
        tx.RunSqlStatement("DELETE FROM login_attempts WHERE kind = $1",
            std::string(DbSchema::kLoginAttemptsKindCurrentPassword));
        tx.RunSqlStatement(
            "UPDATE people SET locked_until = now_us() + 3600000000 WHERE email = $1",
            std::string("u@example.com"));
        EXPECT_EQ(gate.CheckBeforeCurrentPassword(tx, secrets, personId, "10.0.0.2"),
                  LoginGateResult::Allow);
    });
}

// ---------- CheckBeforeVerify ----------

TEST(LoginGateTest, VerifyAllowWhenUnderThreshold) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VerifyAllowWhenUnderThreshold", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        secrets->AddSecret(tx,
            Secrets::kAuthVerifyMaxFailuresPerIpPerWindow, "5");
        secrets->AddSecret(tx,
            Secrets::kAuthVerifyFailureWindowInMicros,
            std::to_string(60LL * 1000000LL));

        InsertFailures(tx, testDb.GetDatabaseHelper(), 2,
            "n/a", "10.0.0.1",
            DbSchema::kLoginAttemptsKindVerify);

        LoginGate gate(testDb.GetDatabaseHelper());
        EXPECT_EQ(gate.CheckBeforeVerify(tx, secrets, "10.0.0.1"),
                  LoginGateResult::Allow);
    });
}

TEST(LoginGateTest, VerifyRateLimitedAtThreshold) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VerifyRateLimitedAtThreshold", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        secrets->AddSecret(tx,
            Secrets::kAuthVerifyMaxFailuresPerIpPerWindow, "3");
        secrets->AddSecret(tx,
            Secrets::kAuthVerifyFailureWindowInMicros,
            std::to_string(60LL * 1000000LL));

        InsertFailures(tx, testDb.GetDatabaseHelper(), 3,
            "n/a", "10.0.0.1",
            DbSchema::kLoginAttemptsKindVerify);

        LoginGate gate(testDb.GetDatabaseHelper());
        EXPECT_EQ(gate.CheckBeforeVerify(tx, secrets, "10.0.0.1"),
                  LoginGateResult::RateLimitedIp);
    });
}

TEST(LoginGateTest, VerifyIsScopedToVerifyKindOnly) {
    // Login failures must NOT bleed into the verify gate, and
    // vice-versa — separate buckets.
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("VerifyIsScopedToVerifyKindOnly", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        secrets->AddSecret(tx,
            Secrets::kAuthVerifyMaxFailuresPerIpPerWindow, "2");
        secrets->AddSecret(tx,
            Secrets::kAuthVerifyFailureWindowInMicros,
            std::to_string(60LL * 1000000LL));

        InsertFailures(tx, testDb.GetDatabaseHelper(), 5,
            "n/a", "10.0.0.1",
            DbSchema::kLoginAttemptsKindLogin);

        LoginGate gate(testDb.GetDatabaseHelper());
        EXPECT_EQ(gate.CheckBeforeVerify(tx, secrets, "10.0.0.1"),
                  LoginGateResult::Allow);
    });
}

// ---------- CheckBeforeRemember ----------

TEST(LoginGateTest, RememberRateLimitedAtThreshold) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RememberRateLimitedAtThreshold", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        secrets->AddSecret(tx,
            Secrets::kAuthRememberMaxFailuresPerIpPerWindow, "2");
        secrets->AddSecret(tx,
            Secrets::kAuthRememberFailureWindowInMicros,
            std::to_string(60LL * 1000000LL));

        InsertFailures(tx, testDb.GetDatabaseHelper(), 2,
            "n/a", "10.0.0.1",
            DbSchema::kLoginAttemptsKindRemember);

        LoginGate gate(testDb.GetDatabaseHelper());
        EXPECT_EQ(gate.CheckBeforeRemember(tx, secrets, "10.0.0.1"),
                  LoginGateResult::RateLimitedIp);
    });
}

TEST(LoginGateTest, RememberAllowsEmptyIp) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RememberAllowsEmptyIp", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        LoginGate gate(testDb.GetDatabaseHelper());
        EXPECT_EQ(gate.CheckBeforeRemember(tx, secrets, /*ip=*/""),
                  LoginGateResult::Allow);
    });
}

// ---------- CheckBeforeForgotPassword (Finishing website Phase 11) ----------

void SeedForgotPasswordSecrets(
    Transaction& tx,
    Secrets::Test::SecretsHelperTestPtr secrets,
    int64_t emailThreshold,
    int64_t ipThreshold) {
    secrets->AddSecret(tx,
        Secrets::kAuthPasswordResetMaxRequestsPerEmailPerWindow,
        std::to_string(emailThreshold));
    secrets->AddSecret(tx,
        Secrets::kAuthPasswordResetMaxRequestsPerIpPerWindow,
        std::to_string(ipThreshold));
    secrets->AddSecret(tx,
        Secrets::kAuthPasswordResetRequestWindowInMicros,
        std::to_string(60LL * 1000000LL));
}

// Requests are recorded as SUCCESSES (a request always "works"), so these
// rows prove the gate counts volume, not failures.
void InsertRequests(
    Transaction& tx, DatabaseHelper db, int n,
    std::string_view email, std::string_view ip) {
    LoginAttempts attempts(db);
    for (int i = 0; i < n; ++i) {
        attempts.RecordAttempt(tx, email, ip,
            DbSchema::kLoginAttemptsKindPasswordResetRequest, /*success=*/true);
    }
}

TEST(LoginGateTest, ForgotPasswordAllowsUnderTheCaps) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ForgotPasswordUnderCaps", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        SeedForgotPasswordSecrets(tx, secrets, 3, 5);
        InsertRequests(tx, testDb.GetDatabaseHelper(), 2, "u@example.com", "10.0.0.1");

        LoginGate gate(testDb.GetDatabaseHelper());
        EXPECT_EQ(gate.CheckBeforeForgotPassword(
                      tx, secrets, "u@example.com", "10.0.0.1"),
                  LoginGateResult::Allow);
    });
}

TEST(LoginGateTest, ForgotPasswordCapsRequestsPerEmail) {
    // The inbox-flooding case: many IPs, one victim address.
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ForgotPasswordPerEmail", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        SeedForgotPasswordSecrets(tx, secrets, /*emailThreshold=*/3, /*ipThreshold=*/100);
        for (int i = 0; i < 3; ++i) {
            InsertRequests(tx, testDb.GetDatabaseHelper(), 1,
                "victim@example.com", "10.0.0." + std::to_string(i));
        }

        LoginGate gate(testDb.GetDatabaseHelper());
        EXPECT_EQ(gate.CheckBeforeForgotPassword(
                      tx, secrets, "Victim@Example.com", "203.0.113.7"),
                  LoginGateResult::RateLimitedEmail);
        // Another address from the same fresh IP is still fine.
        EXPECT_EQ(gate.CheckBeforeForgotPassword(
                      tx, secrets, "someone-else@example.com", "203.0.113.7"),
                  LoginGateResult::Allow);
    });
}

TEST(LoginGateTest, ForgotPasswordCapsRequestsPerIp) {
    // One IP spraying many addresses.
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ForgotPasswordPerIp", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        SeedForgotPasswordSecrets(tx, secrets, /*emailThreshold=*/100, /*ipThreshold=*/3);
        for (int i = 0; i < 3; ++i) {
            InsertRequests(tx, testDb.GetDatabaseHelper(), 1,
                "spray" + std::to_string(i) + "@example.com", "10.0.0.1");
        }

        LoginGate gate(testDb.GetDatabaseHelper());
        EXPECT_EQ(gate.CheckBeforeForgotPassword(
                      tx, secrets, "fresh@example.com", "10.0.0.1"),
                  LoginGateResult::RateLimitedIp);
        // An empty IP (no proxy plumbing) skips the per-IP bucket.
        EXPECT_EQ(gate.CheckBeforeForgotPassword(
                      tx, secrets, "fresh@example.com", ""),
                  LoginGateResult::Allow);
    });
}

TEST(LoginGateTest, ForgotPasswordIgnoresOtherKinds) {
    // Failed logins and failed resets are different buckets.
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ForgotPasswordOtherKinds", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        SeedForgotPasswordSecrets(tx, secrets, 2, 2);
        InsertFailures(tx, testDb.GetDatabaseHelper(), 5,
            "u@example.com", "10.0.0.1", DbSchema::kLoginAttemptsKindLogin);
        InsertFailures(tx, testDb.GetDatabaseHelper(), 5,
            "u@example.com", "10.0.0.1", DbSchema::kLoginAttemptsKindPasswordReset);

        LoginGate gate(testDb.GetDatabaseHelper());
        EXPECT_EQ(gate.CheckBeforeForgotPassword(
                      tx, secrets, "u@example.com", "10.0.0.1"),
                  LoginGateResult::Allow);
    });
}

TEST(LoginGateTest, ForgotPasswordDefaultsAreFivePerEmailAndTwentyPerIp) {
    // The plan's numbers, with no secrets row at all (an upgraded database
    // gets the code's defaults until someone adds one).
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ForgotPasswordDefaults", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        secrets->AddSecret(tx, Secrets::kAuthPasswordResetMaxRequestsPerEmailPerWindow, "");
        secrets->AddSecret(tx, Secrets::kAuthPasswordResetMaxRequestsPerIpPerWindow, "");
        secrets->AddSecret(tx, Secrets::kAuthPasswordResetRequestWindowInMicros, "");
        LoginGate gate(testDb.GetDatabaseHelper());

        InsertRequests(tx, testDb.GetDatabaseHelper(), 4, "u@example.com", "");
        EXPECT_EQ(gate.CheckBeforeForgotPassword(tx, secrets, "u@example.com", ""),
                  LoginGateResult::Allow);
        InsertRequests(tx, testDb.GetDatabaseHelper(), 1, "u@example.com", "");
        EXPECT_EQ(gate.CheckBeforeForgotPassword(tx, secrets, "u@example.com", ""),
                  LoginGateResult::RateLimitedEmail);

        for (int i = 0; i < 19; ++i) {
            InsertRequests(tx, testDb.GetDatabaseHelper(), 1,
                "ip" + std::to_string(i) + "@example.com", "10.9.9.9");
        }
        EXPECT_EQ(gate.CheckBeforeForgotPassword(tx, secrets, "new@example.com", "10.9.9.9"),
                  LoginGateResult::Allow);
        InsertRequests(tx, testDb.GetDatabaseHelper(), 1, "ip19@example.com", "10.9.9.9");
        EXPECT_EQ(gate.CheckBeforeForgotPassword(tx, secrets, "new@example.com", "10.9.9.9"),
                  LoginGateResult::RateLimitedIp);
    });
}

TEST(LoginGateTest, FrameworkSecretDefaultsMatchThePlan) {
    // The seeded defaults (secret_values.cpp) are the ones the plan names:
    // a link lives 60 minutes; 5 requests per address and 20 per IP an hour.
    auto secrets = Secrets::Test::MakeTestSecretsHelper();
    EXPECT_EQ(secrets->LookupSecretTest(Secrets::kAuthPasswordResetTtlMinutes), "60");
    EXPECT_EQ(secrets->LookupSecretTest(
                  Secrets::kAuthPasswordResetMaxRequestsPerEmailPerWindow), "5");
    EXPECT_EQ(secrets->LookupSecretTest(
                  Secrets::kAuthPasswordResetMaxRequestsPerIpPerWindow), "20");
    EXPECT_EQ(secrets->LookupSecretTest(
                  Secrets::kAuthPasswordResetRequestWindowInMicros), "3600000000");
}

// ---------- CheckBeforeRegister ----------

void SeedRegisterSecrets(
    Transaction& tx,
    Secrets::Test::SecretsHelperTestPtr secrets,
    int64_t emailThreshold,
    int64_t ipThreshold) {
    secrets->AddSecret(tx,
        Secrets::kAuthRegisterMaxRequestsPerEmailPerWindow,
        std::to_string(emailThreshold));
    secrets->AddSecret(tx,
        Secrets::kAuthRegisterMaxRequestsPerIpPerWindow,
        std::to_string(ipThreshold));
    secrets->AddSecret(tx,
        Secrets::kAuthRegisterRequestWindowInMicros,
        std::to_string(60LL * 1000000LL));
}

// Recorded as successes, so these rows prove the gate counts volume.
void InsertRegistrations(
    Transaction& tx, DatabaseHelper db, int n,
    std::string_view email, std::string_view ip) {
    LoginAttempts attempts(db);
    for (int i = 0; i < n; ++i) {
        attempts.RecordAttempt(tx, email, ip,
            DbSchema::kLoginAttemptsKindRegister, /*success=*/true);
    }
}

TEST(LoginGateTest, RegisterCapsRequestsPerEmail) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RegisterPerEmail", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        SeedRegisterSecrets(tx, secrets, /*emailThreshold=*/3, /*ipThreshold=*/100);
        LoginGate gate(testDb.GetDatabaseHelper());

        InsertRegistrations(tx, testDb.GetDatabaseHelper(), 2, "victim@example.com", "10.0.0.1");
        EXPECT_EQ(gate.CheckBeforeRegister(tx, secrets, "victim@example.com", "203.0.113.7"),
                  LoginGateResult::Allow);
        InsertRegistrations(tx, testDb.GetDatabaseHelper(), 1, "victim@example.com", "10.0.0.2");
        EXPECT_EQ(gate.CheckBeforeRegister(tx, secrets, "Victim@Example.com", "203.0.113.7"),
                  LoginGateResult::RateLimitedEmail);
        EXPECT_EQ(gate.CheckBeforeRegister(tx, secrets, "other@example.com", "203.0.113.7"),
                  LoginGateResult::Allow);
    });
}

TEST(LoginGateTest, RegisterCapsRequestsPerIp) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RegisterPerIp", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        SeedRegisterSecrets(tx, secrets, /*emailThreshold=*/100, /*ipThreshold=*/3);
        for (int i = 0; i < 3; ++i) {
            InsertRegistrations(tx, testDb.GetDatabaseHelper(), 1,
                "spray" + std::to_string(i) + "@example.com", "10.0.0.1");
        }

        LoginGate gate(testDb.GetDatabaseHelper());
        EXPECT_EQ(gate.CheckBeforeRegister(tx, secrets, "fresh@example.com", "10.0.0.1"),
                  LoginGateResult::RateLimitedIp);
        EXPECT_EQ(gate.CheckBeforeRegister(tx, secrets, "fresh@example.com", "10.0.0.2"),
                  LoginGateResult::Allow);
        // An empty IP (no proxy plumbing) skips the per-IP bucket.
        EXPECT_EQ(gate.CheckBeforeRegister(tx, secrets, "fresh@example.com", ""),
                  LoginGateResult::Allow);
    });
}

TEST(LoginGateTest, RegisterAndForgotPasswordCountSeparately) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RegisterOwnKind", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        SeedRegisterSecrets(tx, secrets, 2, 2);
        SeedForgotPasswordSecrets(tx, secrets, 2, 2);
        LoginGate gate(testDb.GetDatabaseHelper());

        InsertRequests(tx, testDb.GetDatabaseHelper(), 5, "a@example.com", "10.0.0.1");
        EXPECT_EQ(gate.CheckBeforeRegister(tx, secrets, "a@example.com", "10.0.0.1"),
                  LoginGateResult::Allow);
        InsertRegistrations(tx, testDb.GetDatabaseHelper(), 5, "b@example.com", "10.0.0.2");
        EXPECT_EQ(gate.CheckBeforeForgotPassword(tx, secrets, "b@example.com", "10.0.0.2"),
                  LoginGateResult::Allow);
    });
}

TEST(LoginGateTest, RegisterDefaultsAreFivePerEmailAndTwentyPerIpAnHour) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RegisterDefaults", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        // The seeded values, then the code's own for a database with no rows.
        EXPECT_EQ(secrets->LookupSecretTest(
                      Secrets::kAuthRegisterMaxRequestsPerEmailPerWindow), "5");
        EXPECT_EQ(secrets->LookupSecretTest(
                      Secrets::kAuthRegisterMaxRequestsPerIpPerWindow), "20");
        EXPECT_EQ(secrets->LookupSecretTest(
                      Secrets::kAuthRegisterRequestWindowInMicros), "3600000000");
        secrets->AddSecret(tx, Secrets::kAuthRegisterMaxRequestsPerEmailPerWindow, "");
        secrets->AddSecret(tx, Secrets::kAuthRegisterMaxRequestsPerIpPerWindow, "");
        secrets->AddSecret(tx, Secrets::kAuthRegisterRequestWindowInMicros, "");
        LoginGate gate(testDb.GetDatabaseHelper());

        InsertRegistrations(tx, testDb.GetDatabaseHelper(), 4, "u@example.com", "10.9.9.9");
        EXPECT_EQ(gate.CheckBeforeRegister(tx, secrets, "u@example.com", ""),
                  LoginGateResult::Allow);
        InsertRegistrations(tx, testDb.GetDatabaseHelper(), 1, "u@example.com", "10.9.9.9");
        EXPECT_EQ(gate.CheckBeforeRegister(tx, secrets, "u@example.com", ""),
                  LoginGateResult::RateLimitedEmail);

        InsertRegistrations(tx, testDb.GetDatabaseHelper(), 14, "v@example.com", "10.9.9.9");
        EXPECT_EQ(gate.CheckBeforeRegister(tx, secrets, "new@example.com", "10.9.9.9"),
                  LoginGateResult::Allow);
        InsertRegistrations(tx, testDb.GetDatabaseHelper(), 1, "v@example.com", "10.9.9.9");
        EXPECT_EQ(gate.CheckBeforeRegister(tx, secrets, "new@example.com", "10.9.9.9"),
                  LoginGateResult::RateLimitedIp);
    });
}

// ---------- CheckBeforeEmailChangeMail ----------

// The same settings, written as text, so a bad value can be tried.
void SeedRegisterSecrets(
    Transaction& tx,
    Secrets::Test::SecretsHelperTestPtr secrets,
    std::string_view emailThreshold,
    std::string_view ipThreshold,
    std::string_view windowMicros = "60000000") {
    secrets->AddSecret(tx, Secrets::kAuthRegisterMaxRequestsPerEmailPerWindow, emailThreshold);
    secrets->AddSecret(tx, Secrets::kAuthRegisterMaxRequestsPerIpPerWindow, ipThreshold);
    secrets->AddSecret(tx, Secrets::kAuthRegisterRequestWindowInMicros, windowMicros);
}

TEST(LoginGateTest, RegisterCapsRequestsPerIpAfterEmail) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RegisterPerIp", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        SeedRegisterSecrets(tx, secrets, "2", "3");
        LoginGate gate(testDb.GetDatabaseHelper());
        for (int i = 0; i < 2; ++i) {
            InsertRegistrations(tx, testDb.GetDatabaseHelper(), 1, "same@example.com", "10.0.0.1");
        }
        EXPECT_EQ(gate.CheckBeforeRegister(tx, secrets, "fresh@example.com", "10.0.0.1"),
                  LoginGateResult::Allow);
        InsertRegistrations(tx, testDb.GetDatabaseHelper(), 1, "third@example.com", "10.0.0.1");
        EXPECT_EQ(gate.CheckBeforeRegister(tx, secrets, "fresh@example.com", "10.0.0.1"),
                  LoginGateResult::RateLimitedIp);
        // Over both, the email is named first.
        EXPECT_EQ(gate.CheckBeforeRegister(tx, secrets, "same@example.com", "10.0.0.1"),
                  LoginGateResult::RateLimitedEmail);
        // Without an address or an IP there is no bucket to count in.
        EXPECT_EQ(gate.CheckBeforeRegister(tx, secrets, "fresh@example.com", ""),
                  LoginGateResult::Allow);
        EXPECT_EQ(gate.CheckBeforeRegister(tx, secrets, "", "10.0.0.2"), LoginGateResult::Allow);
    });
}

TEST(LoginGateTest, RegisterForgetsRequestsOlderThanTheWindow) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RegisterWindow", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        SeedRegisterSecrets(tx, secrets, "1", "1", /*windowMicros=*/"60000000");
        InsertRegistrations(tx, testDb.GetDatabaseHelper(), 1, "u@example.com", "10.0.0.1");
        LoginGate gate(testDb.GetDatabaseHelper());
        EXPECT_EQ(gate.CheckBeforeRegister(tx, secrets, "u@example.com", "10.0.0.1"),
                  LoginGateResult::RateLimitedEmail);
        tx.RunSqlStatement(
            "UPDATE login_attempts SET attempted_at = attempted_at - 61000000 "
            "WHERE kind = 'register'");
        EXPECT_EQ(gate.CheckBeforeRegister(tx, secrets, "u@example.com", "10.0.0.1"),
                  LoginGateResult::Allow);
    });
}

TEST(LoginGateTest, RegisterCountsOnlyItsOwnKind) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RegisterOwnKind", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        SeedRegisterSecrets(tx, secrets, "2", "2");
        InsertRequests(tx, testDb.GetDatabaseHelper(), 5, "u@example.com", "10.0.0.1");
        InsertFailures(tx, testDb.GetDatabaseHelper(), 5, "u@example.com", "10.0.0.1");
        LoginGate gate(testDb.GetDatabaseHelper());
        EXPECT_EQ(gate.CheckBeforeRegister(tx, secrets, "u@example.com", "10.0.0.1"),
                  LoginGateResult::Allow);
    });
}

TEST(LoginGateTest, RegisterReadsAMissingOrBadSettingAsTheDefault) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("RegisterDefaults", [&](Transaction& tx) {
        LoginGate gate(testDb.GetDatabaseHelper());
        for (int i = 0; i < 4; ++i) {
            InsertRegistrations(tx, testDb.GetDatabaseHelper(), 1, "u@example.com", "");
        }
        for (int i = 0; i < 19; ++i) {
            InsertRegistrations(tx, testDb.GetDatabaseHelper(), 1,
                "ip" + std::to_string(i) + "@example.com", "10.9.9.9");
        }
        const std::vector<std::string> bad =
            {"", "lots", "-1", "0", "5 or so", "99999999999999999999"};
        for (const std::string& value : bad) {
            auto secrets = Secrets::Test::MakeTestSecretsHelper();
            SeedRegisterSecrets(tx, secrets, value, value, value);
            EXPECT_EQ(gate.CheckBeforeRegister(tx, secrets, "u@example.com", ""),
                      LoginGateResult::Allow) << value;
            EXPECT_EQ(gate.CheckBeforeRegister(tx, secrets, "new@example.com", "10.9.9.9"),
                      LoginGateResult::Allow) << value;
        }
        // The fifth for one address, and the twentieth from one IP.
        InsertRegistrations(tx, testDb.GetDatabaseHelper(), 1, "u@example.com", "");
        InsertRegistrations(tx, testDb.GetDatabaseHelper(), 1, "ip19@example.com", "10.9.9.9");
        for (const std::string& value : bad) {
            auto secrets = Secrets::Test::MakeTestSecretsHelper();
            SeedRegisterSecrets(tx, secrets, value, value, value);
            EXPECT_EQ(gate.CheckBeforeRegister(tx, secrets, "u@example.com", ""),
                      LoginGateResult::RateLimitedEmail) << value;
            EXPECT_EQ(gate.CheckBeforeRegister(tx, secrets, "new@example.com", "10.9.9.9"),
                      LoginGateResult::RateLimitedIp) << value;
        }
        auto shipped = Secrets::Test::MakeTestSecretsHelper();
        EXPECT_EQ(shipped->LookupSecretTest(Secrets::kAuthRegisterMaxRequestsPerEmailPerWindow), "5");
        EXPECT_EQ(shipped->LookupSecretTest(Secrets::kAuthRegisterMaxRequestsPerIpPerWindow), "20");
    });
}

// As EmailChangeHelper::RequestChange records them: under the new address and
// under the account, as successes, so these rows prove the gate counts volume.
void InsertEmailChangeMails(
    Transaction& tx, DatabaseHelper db, int n,
    std::string_view newEmail, int64_t personId) {
    LoginAttempts attempts(db);
    for (int i = 0; i < n; ++i) {
        attempts.RecordAttempt(tx, newEmail, "10.0.0.1",
            DbSchema::kLoginAttemptsKindEmailChange, /*success=*/true);
        attempts.RecordAttempt(tx, LoginGate::AccountKey(personId), "10.0.0.1",
            DbSchema::kLoginAttemptsKindEmailChange, /*success=*/true);
    }
}

void SeedEmailChangeSecrets(
    Transaction& tx, Secrets::Test::SecretsHelperTestPtr secrets,
    int64_t addressThreshold, int64_t accountThreshold) {
    secrets->AddSecret(tx, Secrets::kAuthEmailChangeMaxMailsPerAddressPerWindow,
        std::to_string(addressThreshold));
    secrets->AddSecret(tx, Secrets::kAuthEmailChangeMaxMailsPerAccountPerWindow,
        std::to_string(accountThreshold));
    secrets->AddSecret(tx, Secrets::kAuthEmailChangeMailWindowInMicros,
        std::to_string(60LL * 1000000LL));
}

TEST(LoginGateTest, EmailChangeCapsMailsPerNewAddressWhoeverAsks) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EmailChangePerAddress", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        SeedEmailChangeSecrets(tx, secrets, /*addressThreshold=*/2, /*accountThreshold=*/100);
        LoginGate gate(testDb.GetDatabaseHelper());

        InsertEmailChangeMails(tx, testDb.GetDatabaseHelper(), 1, "victim@example.com", 1);
        EXPECT_EQ(gate.CheckBeforeEmailChangeMail(tx, secrets, "victim@example.com", 3),
                  LoginGateResult::Allow);
        InsertEmailChangeMails(tx, testDb.GetDatabaseHelper(), 1, "victim@example.com", 2);
        EXPECT_EQ(gate.CheckBeforeEmailChangeMail(tx, secrets, "Victim@Example.com", 3),
                  LoginGateResult::RateLimitedEmail);
        EXPECT_EQ(gate.CheckBeforeEmailChangeMail(tx, secrets, "other@example.com", 3),
                  LoginGateResult::Allow);
    });
}

TEST(LoginGateTest, EmailChangeCapsMailsPerAccountWhateverTheAddress) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EmailChangePerAccount", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        SeedEmailChangeSecrets(tx, secrets, /*addressThreshold=*/100, /*accountThreshold=*/2);
        LoginGate gate(testDb.GetDatabaseHelper());

        InsertEmailChangeMails(tx, testDb.GetDatabaseHelper(), 1, "one@example.com", 1);
        EXPECT_EQ(gate.CheckBeforeEmailChangeMail(tx, secrets, "fresh@example.com", 1),
                  LoginGateResult::Allow);
        InsertEmailChangeMails(tx, testDb.GetDatabaseHelper(), 1, "two@example.com", 1);
        EXPECT_EQ(gate.CheckBeforeEmailChangeMail(tx, secrets, "fresh@example.com", 1),
                  LoginGateResult::RateLimitedAccount);
        // Account 11 is not account 1.
        EXPECT_EQ(gate.CheckBeforeEmailChangeMail(tx, secrets, "fresh@example.com", 11),
                  LoginGateResult::Allow);
    });
}

TEST(LoginGateTest, EmailChangeCountsOnlyItsOwnKindInsideTheWindow) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EmailChangeOwnKind", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        SeedEmailChangeSecrets(tx, secrets, 1, 1);
        LoginGate gate(testDb.GetDatabaseHelper());

        InsertRegistrations(tx, testDb.GetDatabaseHelper(), 3, "a@example.com", "10.0.0.1");
        EXPECT_EQ(gate.CheckBeforeEmailChangeMail(tx, secrets, "a@example.com", 1),
                  LoginGateResult::Allow);
        InsertEmailChangeMails(tx, testDb.GetDatabaseHelper(), 1, "a@example.com", 1);
        EXPECT_EQ(gate.CheckBeforeEmailChangeMail(tx, secrets, "a@example.com", 1),
                  LoginGateResult::RateLimitedEmail);
        // Two minutes on, past the one-minute window.
        tx.RunSqlStatement(
            "UPDATE login_attempts SET attempted_at = attempted_at - 120000000");
        EXPECT_EQ(gate.CheckBeforeEmailChangeMail(tx, secrets, "a@example.com", 1),
                  LoginGateResult::Allow);
    });
}

TEST(LoginGateTest, EmailChangeDefaultsAreFivePerAddressAndFivePerAccountAnHour) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("EmailChangeDefaults", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        // The seeded values, then the code's own for a database with no rows.
        EXPECT_EQ(secrets->LookupSecretTest(
                      Secrets::kAuthEmailChangeMaxMailsPerAddressPerWindow), "5");
        EXPECT_EQ(secrets->LookupSecretTest(
                      Secrets::kAuthEmailChangeMaxMailsPerAccountPerWindow), "5");
        EXPECT_EQ(secrets->LookupSecretTest(
                      Secrets::kAuthEmailChangeMailWindowInMicros), "3600000000");
        secrets->AddSecret(tx, Secrets::kAuthEmailChangeMaxMailsPerAddressPerWindow, "");
        secrets->AddSecret(tx, Secrets::kAuthEmailChangeMaxMailsPerAccountPerWindow, "");
        secrets->AddSecret(tx, Secrets::kAuthEmailChangeMailWindowInMicros, "");
        LoginGate gate(testDb.GetDatabaseHelper());

        InsertEmailChangeMails(tx, testDb.GetDatabaseHelper(), 4, "u@example.com", 1);
        EXPECT_EQ(gate.CheckBeforeEmailChangeMail(tx, secrets, "u@example.com", 2),
                  LoginGateResult::Allow);
        EXPECT_EQ(gate.CheckBeforeEmailChangeMail(tx, secrets, "new@example.com", 1),
                  LoginGateResult::Allow);
        InsertEmailChangeMails(tx, testDb.GetDatabaseHelper(), 1, "u@example.com", 1);
        EXPECT_EQ(gate.CheckBeforeEmailChangeMail(tx, secrets, "u@example.com", 2),
                  LoginGateResult::RateLimitedEmail);
        EXPECT_EQ(gate.CheckBeforeEmailChangeMail(tx, secrets, "new@example.com", 1),
                  LoginGateResult::RateLimitedAccount);
    });
}

TEST(LoginGateTest, AnAccountKeyCanNotBeAnAddress) {
    EXPECT_EQ(LoginGate::AccountKey(42), "person:42");
}

// ---------- CheckBeforeResetPassword ----------

TEST(LoginGateTest, ResetPasswordRateLimitedPerIpOnFailures) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ResetPasswordPerIp", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        secrets->AddSecret(tx,
            Secrets::kAuthPasswordResetMaxFailuresPerIpPerWindow, "3");
        secrets->AddSecret(tx,
            Secrets::kAuthPasswordResetFailureWindowInMicros,
            std::to_string(60LL * 1000000LL));
        LoginGate gate(testDb.GetDatabaseHelper());

        InsertFailures(tx, testDb.GetDatabaseHelper(), 2,
            "n/a", "10.0.0.1", DbSchema::kLoginAttemptsKindPasswordReset);
        // Successes don't count toward a guessing cap.
        LoginAttempts(testDb.GetDatabaseHelper()).RecordAttempt(tx,
            "n/a", "10.0.0.1", DbSchema::kLoginAttemptsKindPasswordReset, true);
        EXPECT_EQ(gate.CheckBeforeResetPassword(tx, secrets, "10.0.0.1"),
                  LoginGateResult::Allow);

        InsertFailures(tx, testDb.GetDatabaseHelper(), 1,
            "n/a", "10.0.0.1", DbSchema::kLoginAttemptsKindPasswordReset);
        EXPECT_EQ(gate.CheckBeforeResetPassword(tx, secrets, "10.0.0.1"),
                  LoginGateResult::RateLimitedIp);
        EXPECT_EQ(gate.CheckBeforeResetPassword(tx, secrets, ""),
                  LoginGateResult::Allow);
    });
}

TEST(LoginGateTest, ResetPasswordIsScopedToItsOwnKind) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("ResetPasswordOwnKind", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        secrets->AddSecret(tx,
            Secrets::kAuthPasswordResetMaxFailuresPerIpPerWindow, "2");
        InsertFailures(tx, testDb.GetDatabaseHelper(), 5,
            "n/a", "10.0.0.1", DbSchema::kLoginAttemptsKindVerify);
        InsertFailures(tx, testDb.GetDatabaseHelper(), 5,
            "n/a", "10.0.0.1", DbSchema::kLoginAttemptsKindPasswordResetRequest);

        LoginGate gate(testDb.GetDatabaseHelper());
        EXPECT_EQ(gate.CheckBeforeResetPassword(tx, secrets, "10.0.0.1"),
                  LoginGateResult::Allow);
    });
}

// ---------- CheckBeforePayPalWebhook ----------

TEST(LoginGateTest, PayPalWebhookRateLimitedPerIpOnFailures) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PayPalWebhookPerIp", [&](Transaction& tx) {
        auto secrets = Secrets::Test::MakeTestSecretsHelper();
        secrets->AddSecret(tx,
            Secrets::kPayPalWebhookMaxFailuresPerIpPerWindow, "3");
        LoginGate gate(testDb.GetDatabaseHelper());

        InsertFailures(tx, testDb.GetDatabaseHelper(), 2,
            "", "10.0.0.1", DbSchema::kLoginAttemptsKindPayPalWebhook);
        // Neither PayPal's genuine events nor failed sign-ins count.
        LoginAttempts(testDb.GetDatabaseHelper()).RecordAttempt(tx,
            "", "10.0.0.1", DbSchema::kLoginAttemptsKindPayPalWebhook, true);
        InsertFailures(tx, testDb.GetDatabaseHelper(), 5,
            "", "10.0.0.1", DbSchema::kLoginAttemptsKindLogin);
        EXPECT_EQ(gate.CheckBeforePayPalWebhook(tx, secrets, "10.0.0.1"),
                  LoginGateResult::Allow);

        InsertFailures(tx, testDb.GetDatabaseHelper(), 1,
            "", "10.0.0.1", DbSchema::kLoginAttemptsKindPayPalWebhook);
        EXPECT_EQ(gate.CheckBeforePayPalWebhook(tx, secrets, "10.0.0.1"),
                  LoginGateResult::RateLimitedIp);
        EXPECT_EQ(gate.CheckBeforePayPalWebhook(tx, secrets, "10.0.0.2"),
                  LoginGateResult::Allow);
        EXPECT_EQ(gate.CheckBeforePayPalWebhook(tx, secrets, ""),
                  LoginGateResult::Allow);
    });
}

TEST(LoginGateTest, PayPalWebhookDefaults) {
    auto secrets = Secrets::Test::MakeTestSecretsHelper();
    EXPECT_EQ(secrets->LookupSecretTest(
                  Secrets::kPayPalWebhookMaxFailuresPerIpPerWindow), "20");
    EXPECT_EQ(secrets->LookupSecretTest(
                  Secrets::kPayPalWebhookFailureWindowInMicros), "900000000");
}

}  // namespace
}  // namespace Auth
