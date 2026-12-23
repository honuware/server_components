#include "business_logic/live/guest_view_key.h"

#include <cstddef>

#include "business_logic/auth/auth_helper.h"
#include "business_logic/live/live_records.h"
#include "sql_util/table_helpers/live_participants.h"
#include "sql_util/table_helpers/live_sessions.h"
#include "sql_util/table_helpers/live_signals.h"
#include "sql_util/table_helpers/login_attempts.h"

namespace Live {

namespace {

constexpr size_t kKeyBytes = 32;
// Far more than a key's length; anything longer isn't one, and isn't hashed.
constexpr size_t kMaxKeyLength = 256;
constexpr int64_t kUnknownWindowUs = 15LL * 60 * 1000000;

// A plain hash is enough: the key is 32 random bytes, so there's nothing to guess.
std::string HashKey(std::string_view key) {
    const std::byte* bytes = reinterpret_cast<const std::byte*>(key.data());
    return Auth::AuthHelper().HashBinary(Blob(bytes, bytes + key.size()));
}

// The guest, when they're with the host in a session that isn't over.
std::optional<ParticipantRecord> GuestWithTheHost(
    Transaction& transaction, DatabaseHelper databaseHelper, int64_t participantId) {
    const KeyValueTable row =
        TableHelpers::LiveParticipants(databaseHelper).GetParticipant(transaction, participantId);
    if (row.empty()) {
        return std::nullopt;
    }
    const ParticipantRecord guest = ParticipantFromKeyValueTable(row);
    const KeyValueTable session =
        TableHelpers::LiveSessions(databaseHelper).GetSession(transaction, guest.sessionId);
    if (!guest.IsWithTheHost() || session.empty()
        || !LiveSessionFromKeyValueTable(session).IsOpen()) {
        return std::nullopt;
    }
    return guest;
}

}  // namespace

GuestViewKeys::GuestViewKeys(DatabaseHelper databaseHelper) : databaseHelper_(databaseHelper) {}

std::optional<std::string> GuestViewKeys::Create(
    Transaction& transaction, int64_t participantId, int64_t createdByPersonId) {
    const KeyValueTable row =
        TableHelpers::LiveParticipants(databaseHelper_).GetParticipant(transaction, participantId);
    if (row.empty()) {
        return std::nullopt;
    }
    // Locked, so that a guest who is leaving at this moment isn't left with a key.
    TableHelpers::LiveSessions(databaseHelper_)
        .LockSession(transaction, ParticipantFromKeyValueTable(row).sessionId);
    if (!GuestWithTheHost(transaction, databaseHelper_, participantId).has_value()) {
        return std::nullopt;
    }
    Auth::AuthHelper authHelper;
    const std::string key = authHelper.Base64Encode(authHelper.RandomBytes(kKeyBytes));
    TableHelpers::LiveGuestViewKeys table(databaseHelper_);
    table.RevokeForParticipant(transaction, participantId);
    table.AddKey(transaction, participantId, HashKey(key), createdByPersonId);
    return key;
}

GuestViewKeys::Lookup GuestViewKeys::Find(Transaction& transaction, std::string_view key) const {
    Lookup lookup;
    if (key.empty() || key.size() > kMaxKeyLength) {
        return lookup;
    }
    const KeyValueTable row =
        TableHelpers::LiveGuestViewKeys(databaseHelper_).FindByHash(transaction, HashKey(key));
    if (row.empty()) {
        return lookup;
    }
    lookup.isKnown = true;
    const int64_t participantId = std::stoll(row.at("participant_id"));
    if (row.at("revoked_at").empty()
        && GuestWithTheHost(transaction, databaseHelper_, participantId).has_value()) {
        lookup.participantId = participantId;
    }
    return lookup;
}

bool GuestViewKeys::AllowsUnknownFrom(Transaction& transaction, std::string_view ip) const {
    return ip.empty()
        || TableHelpers::LoginAttempts(databaseHelper_).RecentFailureCountForIp(
               transaction, ip, kGuestViewKeyAttemptKind, kUnknownWindowUs) < kMaxUnknownPerIp;
}

void GuestViewKeys::RecordUnknown(Transaction& transaction, std::string_view ip) const {
    TableHelpers::LoginAttempts(databaseHelper_).RecordAttempt(
        transaction, /*emailLower=*/"", ip, kGuestViewKeyAttemptKind, /*success=*/false);
}

}  // namespace Live
