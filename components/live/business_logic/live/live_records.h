#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "util/types.h"

// The live tables' rows as structs. The table helpers speak KeyValueTable, where
// everything is text and a null reads back as "".
namespace Live {

struct LiveSessionRecord {
    int64_t id = 0;
    std::string title;
    std::string description;
    int64_t scheduledStartAtUs = 0;
    std::string status;       // DbSchema::kLiveStatus...
    std::string provider;     // "" until the broadcast is known
    std::string broadcastId;  // only for somebody who may watch
    std::string visibility;   // DbSchema::kVideoVisibility...
    std::optional<int64_t> videoId;
    std::optional<int64_t> startedAtUs;
    std::optional<int64_t> endedAtUs;
    int64_t createdAtUs = 0;
    int64_t updatedAtUs = 0;
    // From live_session_permissions, not a column of the session's own.
    std::vector<int64_t> permissionIds;

    // Scheduled or live: people can still ask to join and connect.
    bool IsOpen() const;
};

struct ParticipantRecord {
    int64_t id = 0;
    int64_t sessionId = 0;
    int64_t personId = 0;
    std::string name;    // only for the host and the guests on stage
    std::string status;  // DbSchema::kParticipant...
    bool agreedToRecording = false;
    bool agreedToBeingShown = false;
    bool confirmedAdult = false;
    std::optional<int64_t> consentedAtUs;
    std::string consentVersion;
    int64_t requestedAtUs = 0;
    std::optional<int64_t> invitedAtUs;
    std::optional<int64_t> onStageAtUs;
    std::optional<int64_t> closedAtUs;

    // Invited or on stage: the host's guest, who may connect.
    bool IsWithTheHost() const;
    // Agreed to all it takes to be recorded and shown.
    bool HasConsented() const;
};

LiveSessionRecord LiveSessionFromKeyValueTable(const KeyValueTable& row);
ParticipantRecord ParticipantFromKeyValueTable(const KeyValueTable& row);

}  // namespace Live
