#pragma once

#include <cstdint>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// CRUD for `video_templates` (db_schema/video_templates.h). What a valid template
// is belongs to Video::VideoTemplateService.
class VideoTemplates {
public:
    explicit VideoTemplates(DatabaseHelper databaseHelper);

    // Adds a template and returns its ID.
    int64_t AddTemplate(Transaction& transaction, const KeyValueTable& row);
    // The row, or an empty table.
    KeyValueTable GetTemplate(Transaction& transaction, int64_t templateId) const;
    // Every template, by kind and then name.
    KeyValueTableArray ListAll(Transaction& transaction) const;
    // Changes the columns given and stamps updated_at. False when there's no
    // such template.
    bool UpdateTemplate(Transaction& transaction, int64_t templateId, const KeyValueTable& changes);
    // Takes the default mark off whichever template of the kind has it.
    void ClearDefault(Transaction& transaction, std::string_view kind);
    // False when there's no such template.
    bool DeleteTemplate(Transaction& transaction, int64_t templateId);

    // Until the transaction ends, no other one can write to the table; reading
    // goes on. Two people making a default at the same moment take turns.
    void LockForWriting(Transaction& transaction);

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace TableHelpers
