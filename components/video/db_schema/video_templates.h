#pragma once

#include <string_view>

#include "sql_util/database_access/transaction.h"
#include "sql_util/schema/database_info.h"

namespace DbSchema {

	// A design a site draws around its videos: an intro, an outro, a name strip
	// and so on. Only the description is here. Whatever draws it (a desktop app,
	// say) reads it through the routes; the server never does.
	//
	// Not registered for the admin tables: the raw editor would skip the checks
	// Video::VideoTemplateService makes.
	inline constexpr std::string_view kVideoTemplatesTable = "video_templates";
	inline constexpr std::string_view kVideoTemplatesId = "id";
	inline constexpr std::string_view kVideoTemplatesName = "name";
	inline constexpr std::string_view kVideoTemplatesKind = "kind";
	// The brand kit's JSON (business_logic/video/template_design.h has its shape).
	inline constexpr std::string_view kVideoTemplatesDesign = "design";
	inline constexpr std::string_view kVideoTemplatesIsDefault = "is_default";
	// A JSON list of site_assets names. Names, not IDs, because that is how
	// everything refers to a site asset: importing a theme replaces the row and
	// keeps the name.
	inline constexpr std::string_view kVideoTemplatesAssets = "assets";
	inline constexpr std::string_view kVideoTemplatesCreatedAt = "created_at";
	inline constexpr std::string_view kVideoTemplatesUpdatedAt = "updated_at";

	// kVideoTemplatesKind
	inline constexpr std::string_view kVideoTemplateKindIntro = "intro";
	inline constexpr std::string_view kVideoTemplateKindOutro = "outro";
	inline constexpr std::string_view kVideoTemplateKindLowerThird = "lower_third";
	inline constexpr std::string_view kVideoTemplateKindCallout = "callout";
	inline constexpr std::string_view kVideoTemplateKindSectionTitle = "section_title";

	void MakeVideoTemplatesTable(DatabaseInfo databaseInfo);

	// One default per kind, enforced by the database. Safe to run twice.
	void CreateVideoTemplatesIndexes(Transaction& transaction);

}  // namespace DbSchema
