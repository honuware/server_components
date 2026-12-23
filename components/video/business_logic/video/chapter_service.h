#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"

namespace Video {

struct Chapter {
    int64_t startMs = 0;
    std::string title;
    std::optional<int64_t> kindId;
    // Read only: the kind's own, "" without one.
    std::string kindName;
    std::string kindIcon;
};

struct ChapterKind {
    int64_t id = 0;  // 0: a new one
    std::string name;
    std::string icon;
    int64_t sortOrder = 0;
};

struct ChapterResult {
    enum class Outcome { Saved, NotFound, InUse, Invalid };

    Outcome outcome = Outcome::Saved;
    int64_t id = 0;
    // For Invalid: the field at fault and what to tell the person.
    std::string field;
    std::string message;
};

// A video's chapters, and the kinds a chapter can be. Who may change them is the
// routes' question, and so is who may see a video's.
class ChapterService {
public:
    static constexpr size_t kMaxChapters = 500;
    // In characters.
    static constexpr size_t kMaxTitleLength = 200;
    static constexpr size_t kMaxKindNameLength = 50;

    explicit ChapterService(DatabaseHelper databaseHelper);

    // Puts these in place of every chapter the video has, or changes nothing
    // unless the outcome is Saved. The starts must go up, each different, and be
    // inside the video when its length is known.
    ChapterResult Replace(
        Transaction& transaction, int64_t videoId, const std::vector<Chapter>& chapters);
    // First to last.
    std::vector<Chapter> List(Transaction& transaction, int64_t videoId) const;

    std::vector<ChapterKind> ListKinds(Transaction& transaction) const;
    // Adds the kind, or changes the one with its ID.
    ChapterResult SaveKind(Transaction& transaction, const ChapterKind& kind);
    // InUse, and nothing deleted, while a chapter has the kind.
    ChapterResult DeleteKind(Transaction& transaction, int64_t kindId);

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace Video
