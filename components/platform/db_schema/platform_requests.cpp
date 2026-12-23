#include "platform_requests.h"

#include <initializer_list>
#include <string>

namespace DbSchema {

namespace {

// "column IN ('a', 'b')", for a check constraint.
std::string OneOf(std::string_view column, std::initializer_list<std::string_view> values) {
	std::string expression = std::string(column) + " IN (";
	bool first = true;
	for (std::string_view value : values) {
		expression += std::string(first ? "'" : ", '") + std::string(value) + "'";
		first = false;
	}
	return expression + ")";
}

}  // namespace

void MakePlatformRequestsTable(DatabaseInfo databaseInfo) {
	constexpr std::string_view table = kPlatformRequestsTable;
	databaseInfo.AddTable(table);
	databaseInfo.AddColumnPrimaryKey(table, kPlatformRequestsId, DB_TYPE_BIGSERIAL);
	for (std::string_view column : {
			kPlatformRequestsSiteKey, kPlatformRequestsStudioName, kPlatformRequestsSenderName,
			kPlatformRequestsSenderRole, kPlatformRequestsSenderEmail, kPlatformRequestsKind,
			kPlatformRequestsWords, kPlatformRequestsPage }) {
		databaseInfo.AddColumnSimple(table, column, DB_TYPE_STRING);
	}
	databaseInfo.AddColumnNotNullableWithDefault(
		table, kPlatformRequestsCreatedUs, DB_TYPE_BIGINT, kDatabaseInfoDefaultNow);
	databaseInfo.AddColumnSimple(table, kPlatformRequestsStatus, DB_TYPE_STRING);
	databaseInfo.AddColumnNullable(table, kPlatformRequestsAnswer, DB_TYPE_STRING);
	databaseInfo.AddColumnNullable(table, kPlatformRequestsAnsweredUs, DB_TYPE_BIGINT);
	databaseInfo.AddCheckConstraint(
		table, kPlatformRequestsSenderRoleCheck,
		OneOf(kPlatformRequestsSenderRole, {
			kPlatformRequestsSenderRoleStaff, kPlatformRequestsSenderRoleAdmin }));
	databaseInfo.AddCheckConstraint(
		table, kPlatformRequestsKindCheck,
		OneOf(kPlatformRequestsKind, {
			kPlatformRequestsKindQuestion, kPlatformRequestsKindFeatureRequest }));
	databaseInfo.AddCheckConstraint(
		table, kPlatformRequestsStatusCheck,
		OneOf(kPlatformRequestsStatus, {
			kPlatformRequestsStatusNew, kPlatformRequestsStatusAnswered,
			kPlatformRequestsStatusApproved, kPlatformRequestsStatusDeclined,
			kPlatformRequestsStatusFiled, kPlatformRequestsStatusShipped }));
}

}  // namespace DbSchema
