#pragma once

#include <string_view>
#include <vector>

#include "sql_util/database_access/transaction.h"
#include "sql_util/schema/database_info.h"

namespace DbSchema {

	// Helpdesk Phase 2: everything the assistant stores. One header for the
	// cluster, as photos.h is for photos.
	//
	// Privacy: conversations hold people's own words. Like auth_events, none of
	// these tables is on an admin list or the allowed list, so the generic CRUD
	// endpoints and Manage Data can neither read nor write them.
	//
	// Every column that names a person references people, so a deleted person's
	// rows go with them (the DDL generator's foreign keys cascade). A signed-out
	// visitor is nobody in people: they have a row of their own, and what names
	// them goes with that.
	//
	// A `*_date_us` column is a calendar date token (util/date_time_util.h): UTC
	// midnight of the studio's own date, whatever its time zone. A month is the
	// token of its 1st.

	// Who is asking. Everyone is in exactly one tier, and each has its own
	// switch and limits (Assistant::Tier).
	inline constexpr std::string_view kAssistantTierVisitor = "visitor";
	inline constexpr std::string_view kAssistantTierMember = "member";
	inline constexpr std::string_view kAssistantTierStaff = "staff";
	inline constexpr std::string_view kAssistantTierAdmin = "admin";

	// ---- assistant_visitors ----
	// Helpdesk Phase 12: a browser, not a person. Someone signed out who read the
	// visitors' notice; the row's key is in a signed cookie of theirs.
	inline constexpr std::string_view kAssistantVisitorsTable = "assistant_visitors";
	inline constexpr std::string_view kAssistantVisitorsId = "id";
	// What the cookie holds: random, and nothing about them.
	inline constexpr std::string_view kAssistantVisitorsVisitorKey = "visitor_key";
	// Their network address when they last did something, scrambled with the
	// site's own key. The address itself is stored nowhere.
	inline constexpr std::string_view kAssistantVisitorsAddressKey = "address_key";
	// The notice they pressed Got it on, and when. The cookie lasts from then.
	inline constexpr std::string_view kAssistantVisitorsNoticeVersion = "notice_version";
	inline constexpr std::string_view kAssistantVisitorsAcknowledgedUs = "acknowledged_us";
	inline constexpr std::string_view kAssistantVisitorsCreatedUs = "created_us";

	// ---- assistant_conversations ----
	inline constexpr std::string_view kAssistantConversationsTable = "assistant_conversations";
	inline constexpr std::string_view kAssistantConversationsId = "id";
	// Exactly one of the two is set: a person, or a signed-out visitor.
	inline constexpr std::string_view kAssistantConversationsPersonId = "person_id";
	inline constexpr std::string_view kAssistantConversationsVisitorId = "visitor_id";
	inline constexpr std::string_view kAssistantConversationsOneAskerCheck =
		"assistant_conversations_one_asker_check";
	// One of the status constants below.
	inline constexpr std::string_view kAssistantConversationsStatus = "status";
	// The person's tier when it started; the conversation keeps it.
	inline constexpr std::string_view kAssistantConversationsTier = "tier";
	// Together they name the assistant_prompt_snapshots row every request of
	// this conversation sends. No foreign key: its cascade would delete the
	// conversation with the snapshot.
	inline constexpr std::string_view kAssistantConversationsToolsHash = "tools_hash";
	inline constexpr std::string_view kAssistantConversationsSystemHash = "system_hash";
	inline constexpr std::string_view kAssistantConversationsCreatedUs = "created_us";
	// Retention counts from here.
	inline constexpr std::string_view kAssistantConversationsLastMessageUs = "last_message_us";
	// When the turn being answered started; NULL when none is.
	inline constexpr std::string_view kAssistantConversationsTurnStartedUs = "turn_started_us";
	// The largest prompt any one request sent, in tokens, cached ones included.
	inline constexpr std::string_view kAssistantConversationsLargestPromptTokens = "largest_prompt_tokens";
	// Millionths of a US dollar.
	inline constexpr std::string_view kAssistantConversationsCostMicros = "cost_micros";

	inline constexpr std::string_view kAssistantConversationsStatusOpen = "open";
	inline constexpr std::string_view kAssistantConversationsStatusEnded = "ended";
	// Ended because it grew past the prompt limit.
	inline constexpr std::string_view kAssistantConversationsStatusCapped = "capped";
	inline constexpr std::string_view kAssistantConversationsStatusCheck =
		"assistant_conversations_status_check";
	inline constexpr std::string_view kAssistantConversationsTierCheck =
		"assistant_conversations_tier_check";

	// ---- assistant_prompt_snapshots ----
	// The tools and system text a conversation started with, stored once however
	// many conversations share them.
	inline constexpr std::string_view kAssistantPromptSnapshotsTable = "assistant_prompt_snapshots";
	inline constexpr std::string_view kAssistantPromptSnapshotsId = "id";
	inline constexpr std::string_view kAssistantPromptSnapshotsToolsHash = "tools_hash";
	inline constexpr std::string_view kAssistantPromptSnapshotsSystemHash = "system_hash";
	// JSON text, byte for byte what the request sends. Text, never a JSON
	// column: Claude's prompt cache needs the same bytes each time.
	inline constexpr std::string_view kAssistantPromptSnapshotsToolsJson = "tools_json";
	inline constexpr std::string_view kAssistantPromptSnapshotsSystemJson = "system_json";
	// When a conversation last started with it.
	inline constexpr std::string_view kAssistantPromptSnapshotsLastUsedUs = "last_used_us";

	// ---- assistant_messages ----
	inline constexpr std::string_view kAssistantMessagesTable = "assistant_messages";
	inline constexpr std::string_view kAssistantMessagesId = "id";
	inline constexpr std::string_view kAssistantMessagesConversationId = "conversation_id";
	// 1, 2, 3... within the conversation: the order they are sent back in.
	inline constexpr std::string_view kAssistantMessagesPosition = "position";
	inline constexpr std::string_view kAssistantMessagesRole = "role";
	// The Messages API `content`, exactly as it came or was sent. Text, never a
	// JSON column: Claude checks that its thinking blocks come back unchanged.
	inline constexpr std::string_view kAssistantMessagesContentJson = "content_json";
	// What the panel shows; empty for a message that only carries tool results.
	inline constexpr std::string_view kAssistantMessagesDisplayText = "display_text";
	// What the call that produced it used. 0 for a message nobody generated.
	inline constexpr std::string_view kAssistantMessagesInputTokens = "input_tokens";
	inline constexpr std::string_view kAssistantMessagesOutputTokens = "output_tokens";
	inline constexpr std::string_view kAssistantMessagesCacheReadTokens = "cache_read_tokens";
	inline constexpr std::string_view kAssistantMessagesCacheWrite5mTokens = "cache_write_5m_tokens";
	inline constexpr std::string_view kAssistantMessagesCacheWrite1hTokens = "cache_write_1h_tokens";
	inline constexpr std::string_view kAssistantMessagesCostMicros = "cost_micros";
	inline constexpr std::string_view kAssistantMessagesStopReason = "stop_reason";
	inline constexpr std::string_view kAssistantMessagesCreatedUs = "created_us";
	// NULL until the person presses a thumb.
	inline constexpr std::string_view kAssistantMessagesFeedback = "feedback";
	inline constexpr std::string_view kAssistantMessagesFeedbackNote = "feedback_note";

	inline constexpr std::string_view kAssistantMessagesRoleUser = "user";
	inline constexpr std::string_view kAssistantMessagesRoleAssistant = "assistant";
	inline constexpr std::string_view kAssistantMessagesRoleSystem = "system";
	inline constexpr std::string_view kAssistantMessagesRoleCheck = "assistant_messages_role_check";
	inline constexpr std::string_view kAssistantMessagesFeedbackUp = "up";
	inline constexpr std::string_view kAssistantMessagesFeedbackDown = "down";
	inline constexpr std::string_view kAssistantMessagesFeedbackCheck = "assistant_messages_feedback_check";

	// ---- assistant_actions ----
	// Every confirm card shown, and what became of it.
	inline constexpr std::string_view kAssistantActionsTable = "assistant_actions";
	inline constexpr std::string_view kAssistantActionsId = "id";
	inline constexpr std::string_view kAssistantActionsConversationId = "conversation_id";
	inline constexpr std::string_view kAssistantActionsPersonId = "person_id";
	// The tool call's ID from Claude, unique within the conversation.
	inline constexpr std::string_view kAssistantActionsToolUseId = "tool_use_id";
	inline constexpr std::string_view kAssistantActionsToolName = "tool_name";
	inline constexpr std::string_view kAssistantActionsInputJson = "input_json";
	inline constexpr std::string_view kAssistantActionsCardJson = "card_json";
	inline constexpr std::string_view kAssistantActionsStatus = "status";
	// NULL until it ran.
	inline constexpr std::string_view kAssistantActionsResultJson = "result_json";
	inline constexpr std::string_view kAssistantActionsCreatedUs = "created_us";
	// When it stopped being pending; NULL while it is.
	inline constexpr std::string_view kAssistantActionsDecidedUs = "decided_us";

	inline constexpr std::string_view kAssistantActionsStatusPending = "pending";
	inline constexpr std::string_view kAssistantActionsStatusConfirmed = "confirmed";
	inline constexpr std::string_view kAssistantActionsStatusCancelled = "cancelled";
	inline constexpr std::string_view kAssistantActionsStatusExpired = "expired";
	inline constexpr std::string_view kAssistantActionsStatusDone = "done";
	inline constexpr std::string_view kAssistantActionsStatusFailed = "failed";
	inline constexpr std::string_view kAssistantActionsStatusCheck = "assistant_actions_status_check";

	// ---- assistant_conversation_troubles ----
	// Helpdesk useful 3a: each way a conversation went wrong, once however often
	// it happened. Holds no words and names nobody, and goes with the
	// conversation. A thumbs-down isn't one of them: the message has it.
	inline constexpr std::string_view kAssistantConversationTroublesTable =
		"assistant_conversation_troubles";
	inline constexpr std::string_view kAssistantConversationTroublesId = "id";
	inline constexpr std::string_view kAssistantConversationTroublesConversationId = "conversation_id";
	inline constexpr std::string_view kAssistantConversationTroublesTrouble = "trouble";
	// When it first happened.
	inline constexpr std::string_view kAssistantConversationTroublesCreatedUs = "created_us";

	// The model wrote nothing, twice, and the person got the fixed line.
	inline constexpr std::string_view kAssistantTroubleNoWords = "no_words";
	// An answer cut short: its prompt grew to the ceiling, so its tools were taken away;
	inline constexpr std::string_view kAssistantTroubleLostTools = "lost_tools";
	// it used the model calls or tool calls a turn may have;
	inline constexpr std::string_view kAssistantTroubleOutOfSteps = "out_of_steps";
	// it used the time a turn may take;
	inline constexpr std::string_view kAssistantTroubleOutOfTime = "out_of_time";
	// or it was longer than one reply may be.
	inline constexpr std::string_view kAssistantTroubleTooLong = "too_long";
	// The person asked the same thing again, here or at the start of their next
	// conversation: it's on the one whose answer didn't do.
	inline constexpr std::string_view kAssistantTroubleAskedAgain = "asked_again";
	inline constexpr std::string_view kAssistantConversationTroublesTroubleCheck =
		"assistant_conversation_troubles_trouble_check";

	// ---- assistant_usage_monthly ----
	// One row per studio month and tier. Holds no text and names nobody, so it
	// outlives the conversations.
	inline constexpr std::string_view kAssistantUsageMonthlyTable = "assistant_usage_monthly";
	inline constexpr std::string_view kAssistantUsageMonthlyId = "id";
	inline constexpr std::string_view kAssistantUsageMonthlyMonthDateUs = "month_date_us";
	inline constexpr std::string_view kAssistantUsageMonthlyTier = "tier";
	inline constexpr std::string_view kAssistantUsageMonthlyConversations = "conversations";
	// Messages people sent, not the ones Claude wrote.
	inline constexpr std::string_view kAssistantUsageMonthlyMessages = "messages";
	inline constexpr std::string_view kAssistantUsageMonthlyInputTokens = "input_tokens";
	inline constexpr std::string_view kAssistantUsageMonthlyOutputTokens = "output_tokens";
	inline constexpr std::string_view kAssistantUsageMonthlyCacheReadTokens = "cache_read_tokens";
	inline constexpr std::string_view kAssistantUsageMonthlyCacheWrite5mTokens = "cache_write_5m_tokens";
	inline constexpr std::string_view kAssistantUsageMonthlyCacheWrite1hTokens = "cache_write_1h_tokens";
	inline constexpr std::string_view kAssistantUsageMonthlyCostMicros = "cost_micros";
	// Answers Claude refused to give.
	inline constexpr std::string_view kAssistantUsageMonthlyRefusals = "refusals";
	// The budget (in cents) or group total (in messages) each alert was last
	// sent for; 0 when it hasn't been sent this month. The amount rather than a
	// yes/no, so a budget raised mid-month warns again as it nears the new one.
	// The budget is the whole studio's: its alerts are on whichever tier's row
	// was being written, and count for the month.
	inline constexpr std::string_view kAssistantUsageMonthlyBudgetAlert80Cents = "budget_alert_80_cents";
	inline constexpr std::string_view kAssistantUsageMonthlyBudgetAlert100Cents = "budget_alert_100_cents";
	inline constexpr std::string_view kAssistantUsageMonthlyGroupAlert80Messages = "group_alert_80_messages";
	inline constexpr std::string_view kAssistantUsageMonthlyGroupAlert100Messages = "group_alert_100_messages";
	inline constexpr std::string_view kAssistantUsageMonthlyTierCheck = "assistant_usage_monthly_tier_check";

	// ---- assistant_tool_usage_monthly ----
	inline constexpr std::string_view kAssistantToolUsageMonthlyTable = "assistant_tool_usage_monthly";
	inline constexpr std::string_view kAssistantToolUsageMonthlyId = "id";
	inline constexpr std::string_view kAssistantToolUsageMonthlyMonthDateUs = "month_date_us";
	inline constexpr std::string_view kAssistantToolUsageMonthlyToolName = "tool_name";
	inline constexpr std::string_view kAssistantToolUsageMonthlyCalls = "calls";
	inline constexpr std::string_view kAssistantToolUsageMonthlyRefusals = "refusals";

	// ---- assistant_person_usage_daily ----
	// How many messages a person sent on each studio day: what the per-person
	// limits count. Not counted from assistant_messages, because a studio may
	// keep conversations for as little as a day, and a monthly limit counted
	// from deleted rows would never be reached. Holds no text.
	inline constexpr std::string_view kAssistantPersonUsageDailyTable = "assistant_person_usage_daily";
	inline constexpr std::string_view kAssistantPersonUsageDailyId = "id";
	inline constexpr std::string_view kAssistantPersonUsageDailyPersonId = "person_id";
	inline constexpr std::string_view kAssistantPersonUsageDailyDayDateUs = "day_date_us";
	// The tier each message was sent as; a person's limits count them all.
	inline constexpr std::string_view kAssistantPersonUsageDailyTier = "tier";
	inline constexpr std::string_view kAssistantPersonUsageDailyMessages = "messages";
	inline constexpr std::string_view kAssistantPersonUsageDailyTierCheck =
		"assistant_person_usage_daily_tier_check";

	// ---- assistant_visitor_usage_daily ----
	// The same for visitors, who are counted twice: by their cookie, and by their
	// network address, so a fresh browser on it doesn't start over.
	inline constexpr std::string_view kAssistantVisitorUsageDailyTable = "assistant_visitor_usage_daily";
	inline constexpr std::string_view kAssistantVisitorUsageDailyId = "id";
	inline constexpr std::string_view kAssistantVisitorUsageDailyCountedBy = "counted_by";
	// assistant_visitors' visitor_key or address_key.
	inline constexpr std::string_view kAssistantVisitorUsageDailyCountedKey = "counted_key";
	inline constexpr std::string_view kAssistantVisitorUsageDailyDayDateUs = "day_date_us";
	inline constexpr std::string_view kAssistantVisitorUsageDailyMessages = "messages";

	inline constexpr std::string_view kAssistantVisitorUsageDailyByBrowser = "browser";
	inline constexpr std::string_view kAssistantVisitorUsageDailyByAddress = "address";
	inline constexpr std::string_view kAssistantVisitorUsageDailyCountedByCheck =
		"assistant_visitor_usage_daily_counted_by_check";

	// ---- assistant_notice_acknowledgements ----
	// Who pressed Got it on which version of the first-open notice. Kept past
	// the conversations, as the record that they saw it.
	inline constexpr std::string_view kAssistantNoticeAcknowledgementsTable =
		"assistant_notice_acknowledgements";
	inline constexpr std::string_view kAssistantNoticeAcknowledgementsId = "id";
	inline constexpr std::string_view kAssistantNoticeAcknowledgementsPersonId = "person_id";
	inline constexpr std::string_view kAssistantNoticeAcknowledgementsNoticeVersion = "notice_version";
	inline constexpr std::string_view kAssistantNoticeAcknowledgementsAcknowledgedUs = "acknowledged_us";

	// Every table above, parents before children. The migration and the
	// tests go by this list.
	const std::vector<std::string_view>& AssistantTables();

	// Registers them all. people must be registered first.
	void MakeAssistantTables(DatabaseInfo databaseInfo);

	// The indexes the unique constraints don't already give: a person's recent
	// conversations and actions, and retention's oldest conversations. Safe to
	// run again.
	void CreateAssistantIndexes(Transaction& transaction);

	// The visitors' indexes. Apart from the ones above, whose migration runs
	// before the one that gives an older database these columns.
	void CreateAssistantVisitorIndexes(Transaction& transaction);

}  // namespace DbSchema
