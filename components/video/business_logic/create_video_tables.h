#pragma once

#include <string_view>
#include <vector>

#include "sql_util/database_access/transaction.h"
#include "sql_util/schema/database_info.h"

// The video halves of an app's create_database, called beside the framework's
// (CreateFrameworkTables, PopulateFrameworkTables). An app that calls none of
// them has no video tables.

// The tables CreateVideoTables builds, in foreign-key order. Exposed so a test
// can compare it with MakeVideoTables.
const std::vector<std::string_view>& VideoTableCreationOrder();

// Drops and creates the video tables and their indexes. `databaseInfo` must hold
// the framework's tables and the video ones. For a new database only: an
// existing one gets them from Migration::BuildVideoMigrations().
void CreateVideoTables(Transaction& transaction, DbSchema::DatabaseInfo databaseInfo);

// The rows the video component needs: the manage_videos permission, and photo
// support for `videos` (the poster), and the first chapter kinds. Adds only what's missing, so it is safe to
// run twice, and never changes a row that's there. Which roles hold
// manage_videos is the app's choice; an admin manages videos without it.
void PopulateVideoSeedData(Transaction& transaction);

// The chapter kinds a site starts with, when it has none at all. Part of
// PopulateVideoSeedData; apart for the migration that adds the table.
void PopulateChapterKinds(Transaction& transaction);

// What the admin tables show for video: top-level and nested tables, column
// details, friendly names and display templates. video_share_links is left out on
// purpose (its hash is a credential) and its hash is redacted. So are
// video_templates, chapter_kinds and video_chapters, whose routes make checks the
// raw editor would skip (db_schema/video_templates.h, video_chapters.h). Adds only what's
// missing, so it is safe to run twice.
void PopulateVideoAdminMetadata(Transaction& transaction);
