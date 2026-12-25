#include "business_logic/create_video_tables.h"

#include <string>
#include <utility>

#include "db_schema/admin_column_data_info.h"
#include "db_schema/admin_column_friendly_names.h"
#include "db_schema/admin_column_redactions.h"
#include "db_schema/admin_nested_tables.h"
#include "db_schema/admin_table_display_template.h"
#include "db_schema/admin_table_friendly_names.h"
#include "db_schema/admin_top_level_tables.h"
#include "db_schema/permissions.h"
#include "db_schema/photos.h"
#include "db_schema/video_access_permissions.h"
#include "db_schema/video_chapters.h"
#include "db_schema/video_library.h"
#include "db_schema/video_share_links.h"
#include "db_schema/video_sources.h"
#include "db_schema/video_templates.h"
#include "db_schema/video_transcripts.h"
#include "db_schema/videos.h"
#include "sql_util/database_access/db_and_table_operations.h"

namespace {

using ColumnValue = std::pair<std::string_view, std::string_view>;

// Inserts a row unless one with the same values in the first `keyCount` columns
// is there. In SQL rather than through DbCrud because the migration, which is
// handed only a Transaction, calls it too. Every value is a parameter.
void AddRowIfMissing(
    Transaction& transaction,
    std::string_view table,
    const std::vector<ColumnValue>& values,
    size_t keyCount) {
    ExecParamsHelper params;
    std::string columns;
    std::string selected;
    std::string matches;
    for (size_t i = 0; i < values.size(); ++i) {
        const std::string column(values[i].first);
        const std::string parameter = params.AddParam(values[i].second);
        columns += (i == 0 ? "" : ", ") + column;
        // The cast goes through text, so one form serves a varchar and a boolean.
        const bool isBoolean = values[i].second == "true" || values[i].second == "false";
        selected += (i == 0 ? "" : ", ") + parameter
            + (isBoolean ? "::text::boolean" : "::text");
        if (i < keyCount) {
            matches += (i == 0 ? "" : " AND ") + column + " = " + parameter + "::text";
        }
    }
    transaction.RunSqlStatementHelper(
        "INSERT INTO " + std::string(table) + " (" + columns + ") SELECT " + selected
            + " WHERE NOT EXISTS (SELECT 1 FROM " + std::string(table)
            + " WHERE " + matches + ")",
        params);
}

}  // namespace

const std::vector<std::string_view>& VideoTableCreationOrder() {
    static const std::vector<std::string_view> tables = {
        DbSchema::kVideoCategoriesTable,
        DbSchema::kVideosTable,
        DbSchema::kVideoSourcesTable,
        DbSchema::kVideoAccessPermissionsTable,
        DbSchema::kVideoShareLinksTable,
        DbSchema::kVideoTemplatesTable,
        DbSchema::kChapterKindsTable,
        DbSchema::kVideoChaptersTable,
        DbSchema::kVideoInstructorsTable,
        DbSchema::kVideoTagsTable,
        DbSchema::kVideoTagAssignmentsTable,
        DbSchema::kVideoWatchesTable,
        DbSchema::kVideoSavesTable,
        DbSchema::kVideoSavedViewsTable,
        DbSchema::kVideoTranscriptLinesTable,
        DbSchema::kVideoSearchTotalsTable,
    };
    return tables;
}

void CreateVideoTables(Transaction& transaction, DbSchema::DatabaseInfo databaseInfo) {
    for (std::string_view table : VideoTableCreationOrder()) {
        DbOps::DropIfExistsAndCreateTable(transaction, databaseInfo, table);
    }
    DbSchema::CreateVideoSourcesIndexes(transaction);
    DbSchema::CreateVideoShareLinksIndexes(transaction);
    DbSchema::CreateVideoTemplatesIndexes(transaction);
    DbSchema::CreateVideoLibraryIndexes(transaction);
    DbSchema::CreateVideoTranscriptIndexes(transaction);
}

void PopulateVideoSeedData(Transaction& transaction) {
    AddRowIfMissing(transaction, DbSchema::kPermissionsTable, {
        { DbSchema::kPermissionsName, DbSchema::kPermissionManageVideos },
        { DbSchema::kPermissionsDescription, DbSchema::kPermissionManageVideosDescription },
        { DbSchema::kPermissionsIsPricingEligible, "false" },
    }, 1);
    AddRowIfMissing(transaction, DbSchema::kPhotoSupportTables, {
        { DbSchema::kPhotoSupportTablesTableName, DbSchema::kVideosTable },
    }, 1);
    PopulateChapterKinds(transaction);
}

void PopulateChapterKinds(Transaction& transaction) {
    // All or none: a site that renamed or deleted one doesn't get it back.
    transaction.RunSqlStatement(
        "INSERT INTO chapter_kinds (name, icon, sort_order) "
        "SELECT k.name, k.icon, k.sort_order FROM (VALUES "
        "('Explanation', 'lightbulb', 1), ('Breakdown', 'format_list_numbered', 2), "
        "('Demo', 'play_circle', 3), ('Practice', 'fitness_center', 4), "
        "('Q&A', 'help', 5)) AS k (name, icon, sort_order) "
        "WHERE NOT EXISTS (SELECT 1 FROM chapter_kinds)");
}

void PopulateVideoAdminMetadata(Transaction& transaction) {
    using namespace DbSchema;

    // A table with per-column details must be top-level as well, or the editor
    // never reads them.
    for (std::string_view table : {
             kVideosTable, kVideoSourcesTable, kVideoAccessPermissionsTable }) {
        AddRowIfMissing(transaction, kAdminTopLevelTablesTable,
            { { kAdminTopLevelTablesName, table } }, 1);
    }
    for (std::string_view table : { kVideoSourcesTable, kVideoAccessPermissionsTable }) {
        AddRowIfMissing(transaction, kAdminNestedTablesTable,
            { { kAdminNestedTablesName, table } }, 1);
    }

    AddRowIfMissing(transaction, kAdminColumnRedactionsTable, {
        { kAdminColumnRedactionsTableName, kVideoShareLinksTable },
        { kAdminColumnRedactionsColumnName, kVideoShareLinksTokenHash },
    }, 2);

    auto addColumn = [&](std::string_view table, std::string_view column,
                         std::string_view label, std::string_view hint,
                         std::string_view inputType, bool required, bool readOnly = false) {
        std::vector<ColumnValue> values = {
            { kAdminColumnDataInfoTableName, table },
            { kAdminColumnDataInfoColumnName, column },
            { kAdminColumnDataInfoLabel, label },
            { kAdminColumnDataInfoHint, hint },
            { kAdminColumnDataInfoHtmlInputType, inputType },
            { kAdminColumnDataInfoRequired, required ? "true" : "false" },
        };
        if (readOnly) {
            values.push_back({ kAdminColumnDataInfoReadonly, "true" });
        }
        AddRowIfMissing(transaction, kAdminColumnDataInfoTable, values, 2);
    };
    addColumn(kVideosTable, kVideosTitle, "Title", "The video's title", "text", true);
    addColumn(kVideosTable, kVideosDescription, "Description", "Shown under the video", "text", false);
    addColumn(kVideosTable, kVideosOwnerPersonId, "Owner", "The person whose video it is", "number", true);
    addColumn(kVideosTable, kVideosStatus, "Status", "draft, ready or archived", "text", true);
    addColumn(kVideosTable, kVideosVisibility, "Who can watch",
        "private, link, signed_in, permission or public", "text", true);
    addColumn(kVideosTable, kVideosDurationMs, "Length (ms)", "The video's length in milliseconds", "number", false);
    addColumn(kVideosTable, kVideosCreatedAt, "Created", "When the video was added", "date", false, true);
    addColumn(kVideosTable, kVideosUpdatedAt, "Updated", "When the video was last changed", "date", false, true);
    addColumn(kVideoSourcesTable, kVideoSourcesVideoId, "Video", "The video this source plays", "number", true);
    addColumn(kVideoSourcesTable, kVideoSourcesProvider, "Host", "youtube, file or hls", "text", true);
    addColumn(kVideoSourcesTable, kVideoSourcesExternalRef, "ID or address",
        "The YouTube video ID, or the file's https address", "text", true);
    addColumn(kVideoSourcesTable, kVideoSourcesMimeType, "File type", "For a file, such as video/mp4", "text", false);
    addColumn(kVideoSourcesTable, kVideoSourcesIsPrimary, "Primary", "The source that plays; one per video", "bool", true);
    addColumn(kVideoSourcesTable, kVideoSourcesCreatedAt, "Created", "When the source was added", "date", false, true);
    addColumn(kVideoAccessPermissionsTable, kVideoAccessPermissionsVideoId, "Video", "The video", "number", true);
    addColumn(kVideoAccessPermissionsTable, kVideoAccessPermissionsPermissionId, "Permission",
        "Holders may watch when Who can watch is permission", "number", true);

    auto nameColumn = [&](std::string_view table, std::string_view column, std::string_view name) {
        AddRowIfMissing(transaction, kAdminColumnFriendlyNamesTable, {
            { kAdminColumnFriendlyNamesTableName, table },
            { kAdminColumnFriendlyNamesColumnName, column },
            { kAdminColumnFriendlyNamesFriendlyName, name },
        }, 2);
    };
    nameColumn(kVideosTable, kVideosId, "ID");
    nameColumn(kVideosTable, kVideosTitle, "Title");
    nameColumn(kVideosTable, kVideosDescription, "Description");
    nameColumn(kVideosTable, kVideosOwnerPersonId, "Owner");
    nameColumn(kVideosTable, kVideosStatus, "Status");
    nameColumn(kVideosTable, kVideosVisibility, "Who can watch");
    nameColumn(kVideosTable, kVideosDurationMs, "Length (ms)");
    nameColumn(kVideosTable, kVideosCreatedAt, "Created");
    nameColumn(kVideosTable, kVideosUpdatedAt, "Updated");
    nameColumn(kVideoSourcesTable, kVideoSourcesId, "ID");
    nameColumn(kVideoSourcesTable, kVideoSourcesVideoId, "Video");
    nameColumn(kVideoSourcesTable, kVideoSourcesProvider, "Host");
    nameColumn(kVideoSourcesTable, kVideoSourcesExternalRef, "ID or address");
    nameColumn(kVideoSourcesTable, kVideoSourcesMimeType, "File type");
    nameColumn(kVideoSourcesTable, kVideoSourcesIsPrimary, "Primary");
    nameColumn(kVideoSourcesTable, kVideoSourcesCreatedAt, "Created");
    nameColumn(kVideoAccessPermissionsTable, kVideoAccessPermissionsId, "ID");
    nameColumn(kVideoAccessPermissionsTable, kVideoAccessPermissionsVideoId, "Video");
    nameColumn(kVideoAccessPermissionsTable, kVideoAccessPermissionsPermissionId, "Permission");

    auto nameTable = [&](std::string_view table, std::string_view name, std::string_view description) {
        AddRowIfMissing(transaction, kAdminTableFriendlyNamesTable, {
            { kAdminTableFriendlyNamesName, table },
            { kAdminTableFriendlyNamesFriendlyName, name },
            { kAdminTableFriendlyNamesDescription, description },
        }, 1);
    };
    nameTable(kVideosTable, "Videos", "The site's videos and who can watch each one.");
    nameTable(kVideoSourcesTable, "Video Sources", "Where each video is hosted.");
    nameTable(kVideoAccessPermissionsTable, "Video Permissions",
        "The permissions that open a video, when its Who can watch is permission.");

    auto displayAs = [&](std::string_view table, std::string_view displayTemplate) {
        AddRowIfMissing(transaction, kAdminTableDisplayTemplateTable, {
            { kAdminTableDisplayTemplateName, table },
            { kAdminTableDisplayTemplateTemplate, displayTemplate },
        }, 1);
    };
    displayAs(kVideosTable, "{title}");
    displayAs(kVideoSourcesTable, "{provider}: {external_ref}");
    displayAs(kVideoAccessPermissionsTable, "{video_id} — {permission_id}");
}
