#include "sql_util/table_helpers/video_table_test_support.h"

#include "sql_util/table_helpers/people.h"
#include "sql_util/table_helpers/permissions.h"
#include "sql_util/table_helpers/photo_instances.h"
#include "sql_util/table_helpers/source_photos.h"
#include "sql_util/table_helpers/table_item_photos.h"
#include "sql_util/table_helpers/video_access_permissions.h"
#include "sql_util/table_helpers/video_categories.h"
#include "sql_util/table_helpers/video_instructors.h"
#include "sql_util/table_helpers/video_tags.h"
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

int64_t AddNamedPerson(
    Transaction& transaction, TestDatabaseUtil& testDb, std::string_view email,
    std::string_view firstName, std::string_view lastName) {
    return TableHelpers::People(testDb.GetDatabaseHelper())
        .AddPerson(transaction, email, firstName, lastName, "hash");
}

int64_t AddCategory(Transaction& transaction, TestDatabaseUtil& testDb, std::string_view name) {
    return TableHelpers::VideoCategories(testDb.GetDatabaseHelper()).AddCategory(transaction, name);
}

int64_t TagId(Transaction& transaction, TestDatabaseUtil& testDb, std::string_view name) {
    return TableHelpers::VideoTags(testDb.GetDatabaseHelper()).FindOrCreate(transaction, name);
}

void FileVideo(
    Transaction& transaction, TestDatabaseUtil& testDb, int64_t videoId,
    const std::vector<int64_t>& instructorPersonIds, int64_t categoryId,
    const std::vector<std::string>& tagNames) {
    DatabaseHelper db = testDb.GetDatabaseHelper();
    TableHelpers::VideoInstructors(db).Replace(transaction, videoId, instructorPersonIds);
    TableHelpers::Videos(db).UpdateVideo(transaction, videoId, {
        { "category_id", categoryId == 0 ? std::string() : std::to_string(categoryId) } });
    std::vector<int64_t> tagIds;
    for (const std::string& name : tagNames) {
        tagIds.push_back(TagId(transaction, testDb, name));
    }
    TableHelpers::VideoTags(db).ReplaceForVideo(transaction, videoId, tagIds);
}

void SetAddedAt(Transaction& transaction, int64_t videoId, std::string_view when) {
    transaction.RunSqlStatement(
        "UPDATE videos SET added_at = (EXTRACT(EPOCH FROM $2::timestamptz) * 1000000)::bigint "
        "WHERE id = $1::bigint",
        std::to_string(videoId), std::string(when));
}

void LimitToPermission(
    Transaction& transaction, TestDatabaseUtil& testDb, int64_t videoId, int64_t permissionId) {
    DatabaseHelper db = testDb.GetDatabaseHelper();
    TableHelpers::Videos(db).UpdateVideo(transaction, videoId, { { "visibility", "permission" } });
    TableHelpers::VideoAccessPermissions(db).Replace(transaction, videoId, { permissionId });
}

}  // namespace VideoTest
