#include "make_video_tables.h"

#include "db_schema/video_access_permissions.h"
#include "db_schema/video_chapters.h"
#include "db_schema/video_library.h"
#include "db_schema/video_share_links.h"
#include "db_schema/video_sources.h"
#include "db_schema/video_templates.h"
#include "db_schema/video_transcripts.h"
#include "db_schema/videos.h"

namespace DbSchema {

	void MakeVideoTables(DatabaseInfo databaseInfo) {
		// Before videos, which names a category.
		MakeVideoCategoriesTable(databaseInfo);
		MakeVideosTable(databaseInfo);
		MakeVideoSourcesTable(databaseInfo);
		MakeVideoAccessPermissionsTable(databaseInfo);
		MakeVideoShareLinksTable(databaseInfo);
		MakeVideoTemplatesTable(databaseInfo);
		MakeChapterKindsTable(databaseInfo);
		MakeVideoChaptersTable(databaseInfo);
		MakeVideoInstructorsTable(databaseInfo);
		MakeVideoTagsTable(databaseInfo);
		MakeVideoTagAssignmentsTable(databaseInfo);
		MakeVideoWatchesTable(databaseInfo);
		MakeVideoSavesTable(databaseInfo);
		MakeVideoSavedViewsTable(databaseInfo);
		MakeVideoTranscriptLinesTable(databaseInfo);
		MakeVideoSearchTotalsTable(databaseInfo);
	}

}  // namespace DbSchema
