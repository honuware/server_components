#include "sql_util/table_helpers/video_table_test_support.h"

#include "sql_util/table_helpers/people.h"
#include "sql_util/table_helpers/permissions.h"
#include "sql_util/table_helpers/photo_instances.h"
#include "sql_util/table_helpers/source_photos.h"
#include "sql_util/table_helpers/table_item_photos.h"
#include "sql_util/table_helpers/videos.h"

namespace VideoTest {

int64_t AddPerson(Transaction& transaction, TestDatabaseUtil& testDb, std::string_view email) {
    return TableHelpers::People(testDb.GetDatabaseHelper())
        .AddPerson(transaction, email, "Vi", "Deo", "hash");
}

int64_t AddPermission(Transaction& transaction, TestDatabaseUtil& testDb, std::string_view name) {
    return TableHelpers::Permissions(testDb.GetDatabaseHelper())
        .AddPermission(transaction, name, "For a video test");
}

int64_t AddVideo(
    Transaction& transaction, TestDatabaseUtil& testDb, int64_t ownerPersonId,
    std::string_view title, std::string_view status, std::string_view visibility) {
    return TableHelpers::Videos(testDb.GetDatabaseHelper()).AddVideo(transaction, {
        { "title", std::string(title) },
        { "owner_person_id", std::to_string(ownerPersonId) },
        { "status", std::string(status) },
        { "visibility", std::string(visibility) },
    });
}

int64_t AddPoster(Transaction& transaction, TestDatabaseUtil& testDb, int64_t videoId) {
    DatabaseHelper db = testDb.GetDatabaseHelper();
    transaction.RunSqlStatement(
        "INSERT INTO photo_support_tables (table_name) VALUES ('videos') ON CONFLICT DO NOTHING");
    const int64_t instance = TableHelpers::PhotoInstances(db).AddPhotoInstance(
        transaction, "\\x89504e47", "png", 1, 1);
    const int64_t photo = TableHelpers::SourcePhotos(db).AddSourcePhoto(transaction, instance);
    TableHelpers::TableItemPhotos(db).AddTableItemPhoto(transaction, "videos", videoId, photo);
    return photo;
}

std::string Column(const KeyValueTable& row, std::string_view column) {
    return row.at(std::string(column));
}

}  // namespace VideoTest
