#include "support_access.h"

#include "db_schema/support_access.h"
#include "util/types.h"

namespace TableHelpers {
namespace {

constexpr std::string_view kSelectSignIn =
    "SELECT id, tenant_id, operator_person_id, operator_name, reason, expires_us, used_us "
    "FROM support_sign_ins ";

std::optional<SupportSignInRow> FirstSignIn(const KeyValueTableArray& rows) {
    if (rows.empty()) return std::nullopt;
    const KeyValueTable& values = rows.front();
    SupportSignInRow row;
    row.id = std::stoll(values.at("id"));
    row.tenantId = std::stoll(values.at("tenant_id"));
    row.operatorPersonId = std::stoll(values.at("operator_person_id"));
    row.operatorName = values.at("operator_name");
    row.reason = values.at("reason");
    row.expiresUs = std::stoll(values.at("expires_us"));
    const std::string& used = values.at("used_us");
    if (!used.empty()) row.usedUs = std::stoll(used);
    return row;
}

void AddEvent(Transaction& transaction, const SupportSignInRow& signIn,
    std::string_view kind, const std::string& untilUs) {
    transaction.RunSqlStatement(
        "INSERT INTO support_events (support_sign_in_id, tenant_id, operator_person_id, "
        "operator_name, reason, kind, until_us) VALUES ($1::bigint, $2::bigint, $3::bigint, "
        "$4, $5, $6, NULLIF($7::text, '')::bigint) "
        "ON CONFLICT (support_sign_in_id, kind) DO NOTHING",
        StringFromInt(signIn.id), StringFromInt(signIn.tenantId),
        StringFromInt(signIn.operatorPersonId), signIn.operatorName, signIn.reason, kind, untilUs);
}

}  // namespace

int64_t SupportAccess::AddSignIn(Transaction& transaction, std::string_view tokenHash,
    const SupportSignInRow& row, int64_t lifetimeUs) {
    return std::stoll(transaction.RunSqlStatementReturningOneValue(
        "INSERT INTO support_sign_ins (token_hash, tenant_id, operator_person_id, operator_name, "
        "reason, expires_us) VALUES ($1, $2::bigint, $3::bigint, $4, $5, now_us() + $6::bigint) "
        "RETURNING expires_us",
        tokenHash, StringFromInt(row.tenantId), StringFromInt(row.operatorPersonId),
        row.operatorName, row.reason, StringFromInt(lifetimeUs)));
}

std::optional<SupportSignInRow> SupportAccess::LookupForUpdate(
    Transaction& transaction, std::string_view tokenHash) const {
    return FirstSignIn(transaction.RunSqlStatementReturningKeyValueTableArray(
        std::string(kSelectSignIn) + "WHERE token_hash = $1 FOR UPDATE", tokenHash));
}

void SupportAccess::MarkUsed(
    Transaction& transaction, int64_t id, std::string_view sessionHash) {
    transaction.RunSqlStatement(
        "UPDATE support_sign_ins SET used_us = now_us(), session_hash = NULLIF($2::text, '') "
        "WHERE id = $1::bigint",
        StringFromInt(id), sessionHash);
}

std::optional<SupportSignInRow> SupportAccess::LookupBySession(
    Transaction& transaction, int64_t tenantId, std::string_view sessionHash) const {
    return FirstSignIn(transaction.RunSqlStatementReturningKeyValueTableArray(
        std::string(kSelectSignIn) + "WHERE tenant_id = $1::bigint AND session_hash = $2",
        StringFromInt(tenantId), sessionHash));
}

void SupportAccess::AddStarted(
    Transaction& transaction, const SupportSignInRow& signIn, int64_t untilUs) {
    AddEvent(transaction, signIn, DbSchema::kSupportEventStarted, StringFromInt(untilUs));
}

void SupportAccess::AddEnded(Transaction& transaction, const SupportSignInRow& signIn) {
    AddEvent(transaction, signIn, DbSchema::kSupportEventEnded, "");
}

std::vector<SupportVisitRow> SupportAccess::ListVisits(
    Transaction& transaction, int64_t tenantId, int64_t limit) const {
    std::vector<SupportVisitRow> visits;
    for (const KeyValueTable& values : transaction.RunSqlStatementReturningKeyValueTableArray(
             "SELECT s.support_sign_in_id, s.operator_person_id, s.operator_name, s.reason, "
             "s.when_us AS started_us, LEAST(COALESCE(e.when_us, s.until_us), s.until_us) "
             "AS ended_us, (e.id IS NOT NULL AND e.when_us <= s.until_us) AS signed_out "
             "FROM support_events s LEFT JOIN support_events e "
             "ON e.support_sign_in_id = s.support_sign_in_id AND e.kind = 'ended' "
             "WHERE s.tenant_id = $1::bigint AND s.kind = 'started' "
             "ORDER BY s.id DESC LIMIT $2::bigint",
             StringFromInt(tenantId), StringFromInt(limit))) {
        SupportVisitRow visit;
        visit.signInId = std::stoll(values.at("support_sign_in_id"));
        visit.operatorPersonId = std::stoll(values.at("operator_person_id"));
        visit.operatorName = values.at("operator_name");
        visit.reason = values.at("reason");
        visit.startedUs = std::stoll(values.at("started_us"));
        visit.endedUs = std::stoll(values.at("ended_us"));
        visit.signedOut = StringToBool(values.at("signed_out"));
        visits.push_back(std::move(visit));
    }
    return visits;
}

}  // namespace TableHelpers
