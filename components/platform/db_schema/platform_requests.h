#pragma once

#include "sql_util/schema/database_info.h"

namespace DbSchema {

	// Helpdesk Phase 10: what a studio's staff asked the people who build the
	// site, a question or a feature request, and where each one stands. Every
	// site has the table, but only the platform's own site keeps rows in it
	// (business_logic/tenancy/platform_site.h).
	//
	// A row names a studio and a person of ANOTHER site's database, so it has no
	// foreign keys: it holds the name, role and address the answer needs.
	//
	// It holds people's own words and an address, so, like the assistant's
	// tables, it is on none of the lists the generic CRUD endpoints take their
	// tables from.
	inline constexpr std::string_view kPlatformRequestsTable = "platform_requests";
	inline constexpr std::string_view kPlatformRequestsId = "id";
	// The studio it came from: its site key, and its name as people know it.
	inline constexpr std::string_view kPlatformRequestsSiteKey = "site_key";
	inline constexpr std::string_view kPlatformRequestsStudioName = "studio_name";
	inline constexpr std::string_view kPlatformRequestsSenderName = "sender_name";
	// "staff" or "admin".
	inline constexpr std::string_view kPlatformRequestsSenderRole = "sender_role";
	// Where the answer is emailed. No route gives it out.
	inline constexpr std::string_view kPlatformRequestsSenderEmail = "sender_email";
	inline constexpr std::string_view kPlatformRequestsKind = "kind";
	// Only ever what the person typed.
	inline constexpr std::string_view kPlatformRequestsWords = "words";
	// The page they were on, by its name in the site map; empty when unknown.
	inline constexpr std::string_view kPlatformRequestsPage = "page";
	inline constexpr std::string_view kPlatformRequestsCreatedUs = "created_us";
	inline constexpr std::string_view kPlatformRequestsStatus = "status";
	// The reply to a question, or why a feature request was declined. NULL when
	// there is neither.
	inline constexpr std::string_view kPlatformRequestsAnswer = "answer";
	// NULL while it is new.
	inline constexpr std::string_view kPlatformRequestsAnsweredUs = "answered_us";

	inline constexpr std::string_view kPlatformRequestsSenderRoleStaff = "staff";
	inline constexpr std::string_view kPlatformRequestsSenderRoleAdmin = "admin";
	inline constexpr std::string_view kPlatformRequestsSenderRoleCheck =
		"platform_requests_sender_role_check";

	inline constexpr std::string_view kPlatformRequestsKindQuestion = "question";
	inline constexpr std::string_view kPlatformRequestsKindFeatureRequest = "feature_request";
	inline constexpr std::string_view kPlatformRequestsKindCheck = "platform_requests_kind_check";

	inline constexpr std::string_view kPlatformRequestsStatusNew = "new";
	// A question's end.
	inline constexpr std::string_view kPlatformRequestsStatusAnswered = "answered";
	// A feature request's: declined, or approved, then filed as work, then shipped.
	inline constexpr std::string_view kPlatformRequestsStatusApproved = "approved";
	inline constexpr std::string_view kPlatformRequestsStatusDeclined = "declined";
	inline constexpr std::string_view kPlatformRequestsStatusFiled = "filed";
	inline constexpr std::string_view kPlatformRequestsStatusShipped = "shipped";
	inline constexpr std::string_view kPlatformRequestsStatusCheck = "platform_requests_status_check";

	void MakePlatformRequestsTable(DatabaseInfo databaseInfo);

}  // namespace DbSchema
