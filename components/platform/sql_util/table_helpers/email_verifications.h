#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"
#include "util/secrets/secrets_helper.h"
#include "sql_util/table_helpers/people.h"
#include "sql_util/table_helpers/admin_alerts.h"

namespace TableHelpers {

class EmailVerifications
{
public:
    // Compares a stored token hash against a presented one. Injected by the
    // caller (business_logic/auth passes AuthHelper::ConstantTimeEqual) so this
    // table helper stays pure CRUD and does not depend on the auth layer — see
    // DoEmailVerification. Contract: MUST compare the full byte length in
    // constant time; returning early on the first differing byte would leak the
    // token via timing.
    using TokenComparator =
        std::function<bool(std::string_view stored, std::string_view presented)>;

    EmailVerifications(
        DatabaseHelper databaseHelper,
        Secrets::SecretsHelperPtr secretsHelper);
    EmailVerifications(const EmailVerifications&) = default;
    EmailVerifications& operator=(const EmailVerifications&) = default;
    ~EmailVerifications() = default;

    int64_t AddEmailVerificationByEmail(
        Transaction& transaction,
        std::string_view email,
        std::string_view tokenHash);
    int64_t AddEmailVerificationById(
        Transaction& transaction,
        int64_t personId,
        std::string_view tokenHash);

    StringArray ListExpiredEmailVerifications(Transaction& transaction);
    void DeleteEmailVerification(Transaction& transaction, int64_t id);

    // Deletes all email verifications whose expires_at is strictly less than asOfUs.
    // Returns the count of rows deleted.
    int64_t DeleteExpired(Transaction& transaction, int64_t asOfUs);
    StringArray GetEmailVerificationsOverNumberOfAttempts(
        Transaction& transaction,
        int numberOfAttempts);

    KeyValueTable GetEmailVerificationInfo(
        Transaction& transaction,
        int64_t id);
    KeyValueTable GetEmailVerificationInfoByEmail(
        Transaction& transaction,
        std::string_view email);

    // Atomically claims an attempt slot and, if the presented token matches the
    // stored hash (per compareTokens), consumes the verification row. The
    // caller supplies compareTokens — this keeps the layering one-directional
    // (table helper never reaches up into business_logic/auth).
    bool DoEmailVerification(
        Transaction& transaction,
        std::string_view email,
        std::string_view tokenHash,
        const TokenComparator& compareTokens);

    // A change of email address (security finding S3). For a VERIFIED person
    // this table's one row is their pending change, and its new_email is the
    // address the confirmation link was mailed to (an activation row has
    // none). The token hash is taken over the link's secret AND the new
    // address, so the link can't be pointed at another one. A verified person
    // has no activation row to collide with. Auth::EmailChangeHelper makes
    // the hash and compares it; these only read and write the row, with the
    // caller's expiry rather than the activation window.

    // Stores the person's pending change to `newEmail`, deleting any row they
    // already had first, so asking twice leaves only the second link working.
    // Returns the new row's id.
    int64_t ReplaceForPerson(
        Transaction& transaction,
        int64_t personId,
        std::string_view newEmail,
        std::string_view tokenHash,
        int64_t expiresAtUs);

    // The address the person's pending change is waiting on; "" when they
    // have none, it has expired, or their row is an activation.
    std::string GetPendingNewEmail(Transaction& transaction, int64_t personId);

    // The person's row if it has not expired (token_hash included, for the
    // caller to compare), locked FOR UPDATE until the transaction ends, so two
    // presentations of one link can't both use it. Empty when there is no
    // row or it has expired. Reading it counts nothing: the confirmation
    // endpoint is public, and a count anyone could run up would let a
    // stranger who knows the member's address spend their link.
    KeyValueTable LockLiveForPerson(
        Transaction& transaction,
        int64_t personId);

    void DeleteForPerson(Transaction& transaction, int64_t personId);

private:
    int64_t LookupExpirationWindowMicros(Transaction& transaction) const;
    int LookupAttemptLimit(Transaction& transaction) const;
    int64_t CurrentTimeMicros(Transaction& transaction) const;

    DatabaseHelper databaseHelper_;
    Secrets::SecretsHelperPtr secretsHelper_;
    People people_;
    AdminAlerts adminAlerts_;
};

} // namespace TableHelpers