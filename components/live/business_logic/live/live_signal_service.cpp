#include "business_logic/live/live_signal_service.h"

#include <utility>

#include "business_logic/video/text_rules.h"
#include "db_schema/live_signals.h"
#include "sql_util/table_helpers/live_participants.h"
#include "sql_util/table_helpers/live_sessions.h"
#include "sql_util/table_helpers/live_signals.h"
#include "util/types.h"

namespace Live {

namespace {

using namespace DbSchema;
using Outcome = SendSignalResult::Outcome;

SendSignalResult Failed(Outcome outcome, std::string field = {}, std::string message = {}) {
    SendSignalResult result;
    result.outcome = outcome;
    result.field = std::move(field);
    result.message = std::move(message);
    return result;
}

// A guest talks to the host and to their view, and those two only to the guest.
bool MaySend(std::string_view sender, std::string_view recipient) {
    if (sender == kSignalPartyGuest) {
        return recipient == kSignalPartyHost || recipient == kSignalPartyView;
    }
    return (sender == kSignalPartyHost || sender == kSignalPartyView)
        && recipient == kSignalPartyGuest;
}

}  // namespace

LiveSignalService::LiveSignalService(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {}

std::optional<ParticipantRecord> LiveSignalService::LoadGuest(
    Transaction& transaction, int64_t participantId) const {
    const KeyValueTable row =
        TableHelpers::LiveParticipants(databaseHelper_).GetParticipant(transaction, participantId);
    if (row.empty()) {
        return std::nullopt;
    }
    const ParticipantRecord guest = ParticipantFromKeyValueTable(row);
    const KeyValueTable session =
        TableHelpers::LiveSessions(databaseHelper_).GetSession(transaction, guest.sessionId);
    if (!guest.IsWithTheHost() || session.empty()
        || !LiveSessionFromKeyValueTable(session).IsOpen()) {
        return std::nullopt;
    }
    return guest;
}

std::optional<ParticipantRecord> LiveSignalService::FindGuest(
    Transaction& transaction, int64_t sessionId, int64_t personId) const {
    const KeyValueTable row = TableHelpers::LiveParticipants(databaseHelper_)
        .FindLatest(transaction, sessionId, personId);
    return row.empty() ? std::nullopt
                       : LoadGuest(transaction, ParticipantFromKeyValueTable(row).id);
}

SendSignalResult LiveSignalService::Send(
    Transaction& transaction, int64_t participantId, std::string_view sender,
    std::string_view recipient, std::string_view kind, std::string_view body) {
    const std::optional<ParticipantRecord> before = LoadGuest(transaction, participantId);
    if (!before.has_value()) {
        return Failed(Outcome::NotFound);
    }
    // One message at a time in a session: IDs then come into view in order, so a
    // reader who asks for what's after the last one never misses one that was still
    // being written. The guest is read again once it's held, in case they were
    // removed while this waited.
    TableHelpers::LiveSessions(databaseHelper_).LockSession(transaction, before->sessionId);
    if (!LoadGuest(transaction, participantId).has_value()) {
        return Failed(Outcome::NotFound);
    }
    if (!MaySend(sender, recipient)) {
        return Failed(Outcome::Invalid, "to", "A guest writes to the host or the view, and they to the guest.");
    }
    if (kind != kSignalKindOffer && kind != kSignalKindAnswer && kind != kSignalKindCandidate
        && kind != kSignalKindBye) {
        return Failed(Outcome::Invalid, "kind", "The kind is offer, answer, candidate or bye.");
    }
    if (body.size() > kMaxBodyBytes) {
        return Failed(Outcome::Invalid, "body", "The message is too long: 32 KB at most.");
    }
    if (Video::CheckText(body, kMaxBodyBytes, Video::LineBreaks::Allowed)
        != Video::TextProblem::None) {
        return Failed(Outcome::Invalid, "body", "The message has a character that can't be saved.");
    }
    TableHelpers::LiveSignals signals(databaseHelper_);
    signals.DeleteOlderThan(transaction, kMaxAgeUs);
    if (TableHelpers::LiveParticipants(databaseHelper_).CountSignal(transaction, participantId)
        > kMaxPerMinute) {
        return Failed(Outcome::TooMany);
    }
    if (kind == kSignalKindBye) {
        signals.DeleteBetween(transaction, participantId, sender, recipient);
    } else if (signals.CountForParticipant(transaction, participantId) >= kMaxWaiting) {
        return Failed(Outcome::TooMany);
    }
    SendSignalResult result;
    result.id = signals.AddSignal(transaction, {
        { std::string(kLiveSignalsSessionId), StringFromInt(before->sessionId) },
        { std::string(kLiveSignalsParticipantId), StringFromInt(participantId) },
        { std::string(kLiveSignalsSender), std::string(sender) },
        { std::string(kLiveSignalsRecipient), std::string(recipient) },
        { std::string(kLiveSignalsKind), std::string(kind) },
        { std::string(kLiveSignalsBody), std::string(body) },
    });
    return result;
}

std::vector<SignalRecord> LiveSignalService::Read(
    Transaction& transaction, int64_t sessionId, std::optional<int64_t> participantId,
    std::string_view recipient, int64_t afterId) {
    TableHelpers::LiveSignals signals(databaseHelper_);
    signals.DeleteOlderThan(transaction, kMaxAgeUs);
    std::vector<SignalRecord> found;
    for (const KeyValueTable& row : signals.ListAfter(
             transaction, sessionId, participantId, recipient, afterId, kMaxAgeUs, kMaxPerRead)) {
        SignalRecord signal;
        signal.id = std::stoll(row.at(std::string(kLiveSignalsId)));
        signal.participantId = std::stoll(row.at(std::string(kLiveSignalsParticipantId)));
        signal.sender = row.at(std::string(kLiveSignalsSender));
        signal.kind = row.at(std::string(kLiveSignalsKind));
        signal.body = row.at(std::string(kLiveSignalsBody));
        signal.createdAtUs = std::stoll(row.at(std::string(kLiveSignalsCreatedAt)));
        found.push_back(std::move(signal));
    }
    return found;
}

std::optional<std::vector<SignalRecord>> LiveSignalService::ReadForGuest(
    Transaction& transaction, int64_t participantId, int64_t afterId) {
    const std::optional<ParticipantRecord> guest = LoadGuest(transaction, participantId);
    if (!guest.has_value()) {
        return std::nullopt;
    }
    return Read(transaction, guest->sessionId, participantId, kSignalPartyGuest, afterId);
}

std::optional<std::vector<SignalRecord>> LiveSignalService::ReadForView(
    Transaction& transaction, int64_t participantId, int64_t afterId) {
    const std::optional<ParticipantRecord> guest = LoadGuest(transaction, participantId);
    if (!guest.has_value()) {
        return std::nullopt;
    }
    return Read(transaction, guest->sessionId, participantId, kSignalPartyView, afterId);
}

std::optional<std::vector<SignalRecord>> LiveSignalService::ReadForHost(
    Transaction& transaction, int64_t sessionId, int64_t afterId) {
    const KeyValueTable session =
        TableHelpers::LiveSessions(databaseHelper_).GetSession(transaction, sessionId);
    if (session.empty() || !LiveSessionFromKeyValueTable(session).IsOpen()) {
        return std::nullopt;
    }
    return Read(transaction, sessionId, std::nullopt, kSignalPartyHost, afterId);
}

int64_t LiveSignalService::DeleteOld(Transaction& transaction) {
    return TableHelpers::LiveSignals(databaseHelper_).DeleteOlderThan(transaction, kCleanupAgeUs);
}

}  // namespace Live
