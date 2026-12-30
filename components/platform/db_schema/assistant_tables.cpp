#include "assistant_tables.h"

#include <initializer_list>
#include <string>

#include "people.h"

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

std::string IsATier(std::string_view column) {
	return OneOf(column, {
		kAssistantTierVisitor, kAssistantTierMember, kAssistantTierStaff, kAssistantTierAdmin });
}

// A NOT NULL count, 0 until something is added to it.
void AddCount(DatabaseInfo& databaseInfo, std::string_view table, std::string_view column) {
	databaseInfo.AddColumnNotNullableWithDefault(
		table, column, DB_TYPE_BIGINT, kDatabaseInfoDefaultZero);
}

void AddCreatedNow(DatabaseInfo& databaseInfo, std::string_view table, std::string_view column) {
	databaseInfo.AddColumnNotNullableWithDefault(
		table, column, DB_TYPE_BIGINT, kDatabaseInfoDefaultNow);
}

void MakeVisitors(DatabaseInfo& databaseInfo) {
	constexpr std::string_view table = kAssistantVisitorsTable;
	databaseInfo.AddTable(table);
	databaseInfo.AddColumnPrimaryKey(table, kAssistantVisitorsId, DB_TYPE_BIGSERIAL);
	databaseInfo.AddColumnSimple(table, kAssistantVisitorsVisitorKey, DB_TYPE_STRING);
	databaseInfo.AddColumnSimple(table, kAssistantVisitorsAddressKey, DB_TYPE_STRING);
	databaseInfo.AddColumnSimple(table, kAssistantVisitorsNoticeVersion, DB_TYPE_INT);
	AddCreatedNow(databaseInfo, table, kAssistantVisitorsAcknowledgedUs);
	AddCreatedNow(databaseInfo, table, kAssistantVisitorsCreatedUs);
	databaseInfo.AddUniqueConstraint(table, kAssistantVisitorsVisitorKey);
}

void MakeConversations(DatabaseInfo& databaseInfo) {
	constexpr std::string_view table = kAssistantConversationsTable;
	databaseInfo.AddTable(table);
	databaseInfo.AddColumnPrimaryKey(table, kAssistantConversationsId, DB_TYPE_BIGSERIAL);
	databaseInfo.AddColumnForeignKeyRefNullable(
		kPeopleTable, kPeopleId, table, kAssistantConversationsPersonId);
	databaseInfo.AddColumnForeignKeyRefNullable(
		kAssistantVisitorsTable, kAssistantVisitorsId, table, kAssistantConversationsVisitorId);
	databaseInfo.AddColumnSimple(table, kAssistantConversationsStatus, DB_TYPE_STRING);
	databaseInfo.AddColumnSimple(table, kAssistantConversationsTier, DB_TYPE_STRING);
	databaseInfo.AddColumnSimple(table, kAssistantConversationsToolsHash, DB_TYPE_STRING);
	databaseInfo.AddColumnSimple(table, kAssistantConversationsSystemHash, DB_TYPE_STRING);
	AddCreatedNow(databaseInfo, table, kAssistantConversationsCreatedUs);
	AddCreatedNow(databaseInfo, table, kAssistantConversationsLastMessageUs);
	databaseInfo.AddColumnNullable(table, kAssistantConversationsTurnStartedUs, DB_TYPE_BIGINT);
	AddCount(databaseInfo, table, kAssistantConversationsLargestPromptTokens);
	AddCount(databaseInfo, table, kAssistantConversationsCostMicros);
	databaseInfo.AddCheckConstraint(
		table, kAssistantConversationsStatusCheck,
		OneOf(kAssistantConversationsStatus, {
			kAssistantConversationsStatusOpen, kAssistantConversationsStatusEnded,
			kAssistantConversationsStatusCapped }));
	databaseInfo.AddCheckConstraint(
		table, kAssistantConversationsTierCheck, IsATier(kAssistantConversationsTier));
	databaseInfo.AddCheckConstraint(
		table, kAssistantConversationsOneAskerCheck,
		"(" + std::string(kAssistantConversationsPersonId) + " IS NULL) <> ("
			+ std::string(kAssistantConversationsVisitorId) + " IS NULL)");
}

void MakePromptSnapshots(DatabaseInfo& databaseInfo) {
	constexpr std::string_view table = kAssistantPromptSnapshotsTable;
	databaseInfo.AddTable(table);
	databaseInfo.AddColumnPrimaryKey(table, kAssistantPromptSnapshotsId, DB_TYPE_BIGSERIAL);
	databaseInfo.AddColumnSimple(table, kAssistantPromptSnapshotsToolsHash, DB_TYPE_STRING);
	databaseInfo.AddColumnSimple(table, kAssistantPromptSnapshotsSystemHash, DB_TYPE_STRING);
	databaseInfo.AddColumnSimple(table, kAssistantPromptSnapshotsToolsJson, DB_TYPE_STRING);
	databaseInfo.AddColumnSimple(table, kAssistantPromptSnapshotsSystemJson, DB_TYPE_STRING);
	AddCreatedNow(databaseInfo, table, kAssistantPromptSnapshotsLastUsedUs);
	databaseInfo.AddUniqueConstraint(
		table, kAssistantPromptSnapshotsToolsHash, kAssistantPromptSnapshotsSystemHash);
}

void MakeMessages(DatabaseInfo& databaseInfo) {
	constexpr std::string_view table = kAssistantMessagesTable;
	databaseInfo.AddTable(table);
	databaseInfo.AddColumnPrimaryKey(table, kAssistantMessagesId, DB_TYPE_BIGSERIAL);
	databaseInfo.AddColumnForeignKeyRef(
		kAssistantConversationsTable, kAssistantConversationsId,
		table, kAssistantMessagesConversationId);
	databaseInfo.AddColumnSimple(table, kAssistantMessagesPosition, DB_TYPE_INT);
	databaseInfo.AddColumnSimple(table, kAssistantMessagesRole, DB_TYPE_STRING);
	databaseInfo.AddColumnSimple(table, kAssistantMessagesContentJson, DB_TYPE_STRING);
	databaseInfo.AddColumnSimple(table, kAssistantMessagesDisplayText, DB_TYPE_STRING);
	for (std::string_view column : {
			kAssistantMessagesInputTokens, kAssistantMessagesOutputTokens,
			kAssistantMessagesCacheReadTokens, kAssistantMessagesCacheWrite5mTokens,
			kAssistantMessagesCacheWrite1hTokens, kAssistantMessagesCostMicros }) {
		AddCount(databaseInfo, table, column);
	}
	databaseInfo.AddColumnNullable(table, kAssistantMessagesStopReason, DB_TYPE_STRING);
	AddCreatedNow(databaseInfo, table, kAssistantMessagesCreatedUs);
	databaseInfo.AddColumnNullable(table, kAssistantMessagesFeedback, DB_TYPE_STRING);
	databaseInfo.AddColumnNullable(table, kAssistantMessagesFeedbackNote, DB_TYPE_STRING);
	databaseInfo.AddUniqueConstraint(
		table, kAssistantMessagesConversationId, kAssistantMessagesPosition);
	databaseInfo.AddCheckConstraint(
		table, kAssistantMessagesRoleCheck,
		OneOf(kAssistantMessagesRole, {
			kAssistantMessagesRoleUser, kAssistantMessagesRoleAssistant,
			kAssistantMessagesRoleSystem }));
	databaseInfo.AddCheckConstraint(
		table, kAssistantMessagesFeedbackCheck,
		OneOf(kAssistantMessagesFeedback, {
			kAssistantMessagesFeedbackUp, kAssistantMessagesFeedbackDown }));
}

void MakeActions(DatabaseInfo& databaseInfo) {
	constexpr std::string_view table = kAssistantActionsTable;
	databaseInfo.AddTable(table);
	databaseInfo.AddColumnPrimaryKey(table, kAssistantActionsId, DB_TYPE_BIGSERIAL);
	databaseInfo.AddColumnForeignKeyRef(
		kAssistantConversationsTable, kAssistantConversationsId,
		table, kAssistantActionsConversationId);
	databaseInfo.AddColumnForeignKeyRef(
		kPeopleTable, kPeopleId, table, kAssistantActionsPersonId);
	databaseInfo.AddColumnSimple(table, kAssistantActionsToolUseId, DB_TYPE_STRING);
	databaseInfo.AddColumnSimple(table, kAssistantActionsToolName, DB_TYPE_STRING);
	databaseInfo.AddColumnSimple(table, kAssistantActionsInputJson, DB_TYPE_STRING);
	databaseInfo.AddColumnSimple(table, kAssistantActionsCardJson, DB_TYPE_STRING);
	databaseInfo.AddColumnSimple(table, kAssistantActionsStatus, DB_TYPE_STRING);
	databaseInfo.AddColumnNullable(table, kAssistantActionsResultJson, DB_TYPE_STRING);
	AddCreatedNow(databaseInfo, table, kAssistantActionsCreatedUs);
	databaseInfo.AddColumnNullable(table, kAssistantActionsDecidedUs, DB_TYPE_BIGINT);
	databaseInfo.AddUniqueConstraint(
		table, kAssistantActionsConversationId, kAssistantActionsToolUseId);
	databaseInfo.AddCheckConstraint(
		table, kAssistantActionsStatusCheck,
		OneOf(kAssistantActionsStatus, {
			kAssistantActionsStatusPending, kAssistantActionsStatusConfirmed,
			kAssistantActionsStatusCancelled, kAssistantActionsStatusExpired,
			kAssistantActionsStatusDone, kAssistantActionsStatusFailed }));
}

void MakeConversationTroubles(DatabaseInfo& databaseInfo) {
	constexpr std::string_view table = kAssistantConversationTroublesTable;
	databaseInfo.AddTable(table);
	databaseInfo.AddColumnPrimaryKey(table, kAssistantConversationTroublesId, DB_TYPE_BIGSERIAL);
	databaseInfo.AddColumnForeignKeyRef(
		kAssistantConversationsTable, kAssistantConversationsId,
		table, kAssistantConversationTroublesConversationId);
	databaseInfo.AddColumnSimple(table, kAssistantConversationTroublesTrouble, DB_TYPE_STRING);
	AddCreatedNow(databaseInfo, table, kAssistantConversationTroublesCreatedUs);
	databaseInfo.AddUniqueConstraint(
		table, kAssistantConversationTroublesConversationId, kAssistantConversationTroublesTrouble);
	databaseInfo.AddCheckConstraint(
		table, kAssistantConversationTroublesTroubleCheck,
		OneOf(kAssistantConversationTroublesTrouble, {
			kAssistantTroubleNoWords, kAssistantTroubleLostTools, kAssistantTroubleOutOfSteps,
			kAssistantTroubleOutOfTime, kAssistantTroubleTooLong, kAssistantTroubleAskedAgain }));
}

void MakeUsageMonthly(DatabaseInfo& databaseInfo) {
	constexpr std::string_view table = kAssistantUsageMonthlyTable;
	databaseInfo.AddTable(table);
	databaseInfo.AddColumnPrimaryKey(table, kAssistantUsageMonthlyId, DB_TYPE_BIGSERIAL);
	databaseInfo.AddColumnSimple(table, kAssistantUsageMonthlyMonthDateUs, DB_TYPE_BIGINT);
	databaseInfo.AddColumnSimple(table, kAssistantUsageMonthlyTier, DB_TYPE_STRING);
	for (std::string_view column : {
			kAssistantUsageMonthlyConversations, kAssistantUsageMonthlyMessages,
			kAssistantUsageMonthlyInputTokens, kAssistantUsageMonthlyOutputTokens,
			kAssistantUsageMonthlyCacheReadTokens, kAssistantUsageMonthlyCacheWrite5mTokens,
			kAssistantUsageMonthlyCacheWrite1hTokens, kAssistantUsageMonthlyCostMicros,
			kAssistantUsageMonthlyRefusals,
			kAssistantUsageMonthlyBudgetAlert80Cents, kAssistantUsageMonthlyBudgetAlert100Cents,
			kAssistantUsageMonthlyGroupAlert80Messages, kAssistantUsageMonthlyGroupAlert100Messages }) {
		AddCount(databaseInfo, table, column);
	}
	databaseInfo.AddUniqueConstraint(
		table, kAssistantUsageMonthlyMonthDateUs, kAssistantUsageMonthlyTier);
	databaseInfo.AddCheckConstraint(
		table, kAssistantUsageMonthlyTierCheck, IsATier(kAssistantUsageMonthlyTier));
}

void MakeToolUsageMonthly(DatabaseInfo& databaseInfo) {
	constexpr std::string_view table = kAssistantToolUsageMonthlyTable;
	databaseInfo.AddTable(table);
	databaseInfo.AddColumnPrimaryKey(table, kAssistantToolUsageMonthlyId, DB_TYPE_BIGSERIAL);
	databaseInfo.AddColumnSimple(table, kAssistantToolUsageMonthlyMonthDateUs, DB_TYPE_BIGINT);
	databaseInfo.AddColumnSimple(table, kAssistantToolUsageMonthlyToolName, DB_TYPE_STRING);
	AddCount(databaseInfo, table, kAssistantToolUsageMonthlyCalls);
	AddCount(databaseInfo, table, kAssistantToolUsageMonthlyRefusals);
	databaseInfo.AddUniqueConstraint(
		table, kAssistantToolUsageMonthlyMonthDateUs, kAssistantToolUsageMonthlyToolName);
}

void MakePersonUsageDaily(DatabaseInfo& databaseInfo) {
	constexpr std::string_view table = kAssistantPersonUsageDailyTable;
	databaseInfo.AddTable(table);
	databaseInfo.AddColumnPrimaryKey(table, kAssistantPersonUsageDailyId, DB_TYPE_BIGSERIAL);
	databaseInfo.AddColumnForeignKeyRef(
		kPeopleTable, kPeopleId, table, kAssistantPersonUsageDailyPersonId);
	databaseInfo.AddColumnSimple(table, kAssistantPersonUsageDailyDayDateUs, DB_TYPE_BIGINT);
	databaseInfo.AddColumnSimple(table, kAssistantPersonUsageDailyTier, DB_TYPE_STRING);
	AddCount(databaseInfo, table, kAssistantPersonUsageDailyMessages);
	databaseInfo.AddUniqueConstraint(
		table, kAssistantPersonUsageDailyPersonId, kAssistantPersonUsageDailyDayDateUs,
		kAssistantPersonUsageDailyTier);
	databaseInfo.AddCheckConstraint(
		table, kAssistantPersonUsageDailyTierCheck, IsATier(kAssistantPersonUsageDailyTier));
}

void MakeVisitorUsageDaily(DatabaseInfo& databaseInfo) {
	constexpr std::string_view table = kAssistantVisitorUsageDailyTable;
	databaseInfo.AddTable(table);
	databaseInfo.AddColumnPrimaryKey(table, kAssistantVisitorUsageDailyId, DB_TYPE_BIGSERIAL);
	databaseInfo.AddColumnSimple(table, kAssistantVisitorUsageDailyCountedBy, DB_TYPE_STRING);
	databaseInfo.AddColumnSimple(table, kAssistantVisitorUsageDailyCountedKey, DB_TYPE_STRING);
	databaseInfo.AddColumnSimple(table, kAssistantVisitorUsageDailyDayDateUs, DB_TYPE_BIGINT);
	AddCount(databaseInfo, table, kAssistantVisitorUsageDailyMessages);
	databaseInfo.AddUniqueConstraint(
		table, kAssistantVisitorUsageDailyCountedBy, kAssistantVisitorUsageDailyCountedKey,
		kAssistantVisitorUsageDailyDayDateUs);
	databaseInfo.AddCheckConstraint(
		table, kAssistantVisitorUsageDailyCountedByCheck,
		OneOf(kAssistantVisitorUsageDailyCountedBy, {
			kAssistantVisitorUsageDailyByBrowser, kAssistantVisitorUsageDailyByAddress }));
}

void MakeNoticeAcknowledgements(DatabaseInfo& databaseInfo) {
	constexpr std::string_view table = kAssistantNoticeAcknowledgementsTable;
	databaseInfo.AddTable(table);
	databaseInfo.AddColumnPrimaryKey(table, kAssistantNoticeAcknowledgementsId, DB_TYPE_BIGSERIAL);
	databaseInfo.AddColumnForeignKeyRef(
		kPeopleTable, kPeopleId, table, kAssistantNoticeAcknowledgementsPersonId);
	databaseInfo.AddColumnSimple(table, kAssistantNoticeAcknowledgementsNoticeVersion, DB_TYPE_INT);
	AddCreatedNow(databaseInfo, table, kAssistantNoticeAcknowledgementsAcknowledgedUs);
	databaseInfo.AddUniqueConstraint(
		table, kAssistantNoticeAcknowledgementsPersonId,
		kAssistantNoticeAcknowledgementsNoticeVersion);
}

}  // namespace

const std::vector<std::string_view>& AssistantTables() {
	static const std::vector<std::string_view> tables = {
		kAssistantVisitorsTable,
		kAssistantConversationsTable,
		kAssistantPromptSnapshotsTable,
		kAssistantMessagesTable,
		kAssistantActionsTable,
		kAssistantConversationTroublesTable,
		kAssistantUsageMonthlyTable,
		kAssistantToolUsageMonthlyTable,
		kAssistantPersonUsageDailyTable,
		kAssistantVisitorUsageDailyTable,
		kAssistantNoticeAcknowledgementsTable,
	};
	return tables;
}

void MakeAssistantTables(DatabaseInfo databaseInfo) {
	MakeVisitors(databaseInfo);
	MakeConversations(databaseInfo);
	MakePromptSnapshots(databaseInfo);
	MakeMessages(databaseInfo);
	MakeActions(databaseInfo);
	MakeConversationTroubles(databaseInfo);
	MakeUsageMonthly(databaseInfo);
	MakeToolUsageMonthly(databaseInfo);
	MakePersonUsageDaily(databaseInfo);
	MakeVisitorUsageDaily(databaseInfo);
	MakeNoticeAcknowledgements(databaseInfo);
}

void CreateAssistantIndexes(Transaction& transaction) {
	transaction.RunSqlStatement(
		"CREATE INDEX IF NOT EXISTS assistant_conversations_person_last_message_idx "
		"ON assistant_conversations (person_id, last_message_us DESC)");
	transaction.RunSqlStatement(
		"CREATE INDEX IF NOT EXISTS assistant_conversations_last_message_idx "
		"ON assistant_conversations (last_message_us)");
	transaction.RunSqlStatement(
		"CREATE INDEX IF NOT EXISTS assistant_actions_person_created_idx "
		"ON assistant_actions (person_id, created_us DESC)");
}

void CreateAssistantVisitorIndexes(Transaction& transaction) {
	transaction.RunSqlStatement(
		"CREATE INDEX IF NOT EXISTS assistant_conversations_visitor_last_message_idx "
		"ON assistant_conversations (visitor_id, last_message_us DESC)");
	transaction.RunSqlStatement(
		"CREATE INDEX IF NOT EXISTS assistant_visitors_address_created_idx "
		"ON assistant_visitors (address_key, created_us)");
}

}  // namespace DbSchema
