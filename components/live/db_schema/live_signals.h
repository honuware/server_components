#pragma once

#include <string_view>

#include "sql_util/database_access/transaction.h"
#include "sql_util/schema/database_info.h"

namespace DbSchema {

	// The mailbox through which a guest's browser meets the host's: the offers,
	// answers and network addresses WebRTC needs before two sides can connect
	// directly. A row goes when the connection ends, and after 10 minutes at the
	// latest. It holds people's network addresses, so it's never registered for the
	// admin tables.
	inline constexpr std::string_view kLiveSignalsTable = "live_signals";
	// Readers ask for what came after an ID. Live::LiveSignalService writes a
	// session's messages one at a time, so a later one never has a lower ID.
	inline constexpr std::string_view kLiveSignalsId = "id";
	inline constexpr std::string_view kLiveSignalsSessionId = "live_session_id";
	// The guest whose connection it's about, whichever way it goes.
	inline constexpr std::string_view kLiveSignalsParticipantId = "participant_id";
	inline constexpr std::string_view kLiveSignalsSender = "sender";
	inline constexpr std::string_view kLiveSignalsRecipient = "recipient";
	inline constexpr std::string_view kLiveSignalsKind = "kind";
	inline constexpr std::string_view kLiveSignalsBody = "body";
	inline constexpr std::string_view kLiveSignalsCreatedAt = "created_at";

	// kLiveSignalsSender and kLiveSignalsRecipient. `view` is the page that shows one
	// guest's picture and nothing else, in the host's recording program.
	inline constexpr std::string_view kSignalPartyGuest = "guest";
	inline constexpr std::string_view kSignalPartyHost = "host";
	inline constexpr std::string_view kSignalPartyView = "view";

	// kLiveSignalsKind
	inline constexpr std::string_view kSignalKindOffer = "offer";
	inline constexpr std::string_view kSignalKindAnswer = "answer";
	inline constexpr std::string_view kSignalKindCandidate = "candidate";
	inline constexpr std::string_view kSignalKindBye = "bye";

	// Keys that let a page without a sign-in show one guest. The hash is a
	// credential: like video_share_links, never registered for the admin tables.
	inline constexpr std::string_view kLiveGuestViewKeysTable = "live_guest_view_keys";
	inline constexpr std::string_view kLiveGuestViewKeysId = "id";
	inline constexpr std::string_view kLiveGuestViewKeysParticipantId = "participant_id";
	inline constexpr std::string_view kLiveGuestViewKeysKeyHash = "key_hash";
	inline constexpr std::string_view kLiveGuestViewKeysCreatedByPersonId = "created_by_person_id";
	inline constexpr std::string_view kLiveGuestViewKeysCreatedAt = "created_at";
	inline constexpr std::string_view kLiveGuestViewKeysRevokedAt = "revoked_at";

	void MakeLiveSignalsTable(DatabaseInfo databaseInfo);
	void MakeLiveGuestViewKeysTable(DatabaseInfo databaseInfo);

	// What the once-a-second reads and the clean-up look by. Safe to run twice.
	void CreateLiveSignalsIndexes(Transaction& transaction);

}  // namespace DbSchema
