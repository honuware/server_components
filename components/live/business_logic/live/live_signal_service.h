#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "business_logic/live/live_records.h"
#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"

namespace Live {

struct SignalRecord {
    int64_t id = 0;
    int64_t participantId = 0;
    std::string sender;  // DbSchema::kSignalParty...
    std::string kind;    // DbSchema::kSignalKind...
    std::string body;
    int64_t createdAtUs = 0;
};

struct SendSignalResult {
    // NotFound: no such guest, or one who isn't with the host any more.
    enum class Outcome { Sent, NotFound, TooMany, Invalid };

    Outcome outcome = Outcome::Sent;
    int64_t id = 0;
    // For Invalid: the field at fault and what to tell the person.
    std::string field;
    std::string message;
};

// The mailbox through which a guest meets the host and the guest's own view. Each
// message is about one guest: from them to the host or the view, or from either of
// those to them. It only works while that guest is invited or on stage in a session
// that isn't over; from then on every call answers as if there were no such guest.
//
// Who the caller is, is the routes' question. A guest is always found by their own
// person ID, so there's nothing they could send to name another.
class LiveSignalService {
public:
    static constexpr size_t kMaxBodyBytes = 32 * 1024;
    // About one guest, in both directions together: per minute, and waiting at once.
    static constexpr int64_t kMaxPerMinute = 300;
    static constexpr int64_t kMaxWaiting = 300;
    static constexpr int64_t kMaxAgeUs = 10LL * 60 * 1000000;
    // What the scheduled job deletes. Younger than kMaxAgeUs, so that a job run every
    // minute has cleared each message by then, even when one run is missed.
    static constexpr int64_t kCleanupAgeUs = 8LL * 60 * 1000000;
    // Messages in one answer; the reader asks again after the last one's ID.
    static constexpr int64_t kMaxPerRead = 100;

    explicit LiveSignalService(DatabaseHelper databaseHelper);

    // The person's own place with the host in this session, or empty.
    std::optional<ParticipantRecord> FindGuest(
        Transaction& transaction, int64_t sessionId, int64_t personId) const;

    // A `bye` ends the connection between the two: what they sent each other before
    // it is deleted.
    SendSignalResult Send(
        Transaction& transaction, int64_t participantId, std::string_view sender,
        std::string_view recipient, std::string_view kind, std::string_view body);

    // The messages with an ID over `afterId`, oldest first. Empty (not an empty list)
    // when the guest isn't with the host. A guest gets what the host and the view sent
    // them, and the view gets what its guest sent it.
    std::optional<std::vector<SignalRecord>> ReadForGuest(
        Transaction& transaction, int64_t participantId, int64_t afterId);
    std::optional<std::vector<SignalRecord>> ReadForView(
        Transaction& transaction, int64_t participantId, int64_t afterId);
    // What every guest of the session sent the host. Empty when the session is over
    // or there's none.
    std::optional<std::vector<SignalRecord>> ReadForHost(
        Transaction& transaction, int64_t sessionId, int64_t afterId);

    // For the scheduled job: deletes the messages over kCleanupAgeUs old, in every
    // session, and returns how many. Send and the reads clear old ones too, but only
    // when somebody uses the mailbox.
    int64_t DeleteOld(Transaction& transaction);

private:
    // The guest, when they're with the host in a session that isn't over.
    std::optional<ParticipantRecord> LoadGuest(Transaction& transaction, int64_t participantId) const;
    std::vector<SignalRecord> Read(
        Transaction& transaction, int64_t sessionId, std::optional<int64_t> participantId,
        std::string_view recipient, int64_t afterId);

    DatabaseHelper databaseHelper_;
};

}  // namespace Live
