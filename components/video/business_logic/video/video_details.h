#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"

namespace Video {

struct NamedId {
    int64_t id = 0;
    std::string name;
};

// How a video is filed, and what the person asking has done with it.
struct VideoDetails {
    // Each instructor's person ID and name. Nothing else about a person is read.
    std::vector<NamedId> instructors;
    std::optional<NamedId> category;
    std::vector<NamedId> tags;
    // The three below are the viewer's own and stay as they are when signed out.
    bool saved = false;
    bool finished = false;
    int64_t positionMs = 0;
};

// The details of each of the videos, in a fixed number of queries however many
// there are. `viewerPersonId` is whose watching and saving to read: never
// anybody's but the person asking.
std::map<int64_t, VideoDetails> LoadVideoDetails(
    Transaction& transaction, DatabaseHelper databaseHelper,
    const std::vector<int64_t>& videoIds, std::optional<int64_t> viewerPersonId);

}  // namespace Video
