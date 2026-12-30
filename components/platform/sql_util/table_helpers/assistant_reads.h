#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_common.h"

namespace TableHelpers {

// Helpdesk Phase 10: reads across the assistant's tables
// (db_schema/assistant_tables.h) for Manage > Helpdesk and for a tool that needs
// the conversation it was called from. Changes nothing.
class AssistantReads {
public:
    AssistantReads() = default;
    AssistantReads(const AssistantReads&) = default;
    AssistantReads& operator=(const AssistantReads&) = default;
    ~AssistantReads() = default;

    // ---- Usage. Months are date tokens of their 1st. ----

    // Every tier's row for each month from this one on, oldest first.
    KeyValueTableArray GetUsageSince(Transaction& transaction, int64_t monthDateUs) const;

    // How many people have sent at least `limit` messages since `monthDateUs`.
    // Someone who sent as two tiers counts once, all their messages together (as
    // their limit counts them), in the tier they sent as last. A visitor is a
    // browser; one held only by their network's limit isn't counted.
    int64_t CountPeopleAtLimit(
        Transaction& transaction, int64_t monthDateUs, std::string_view tier, int64_t limit) const;

    // ---- Flagged: conversations with a thumbs-down on some reply. ----

    // Newest first, at most `limit`, starting after the one with id `beforeId`
    // (0: from the newest). id, tier, created_us, last_message_us, and `flags`,
    // how many replies have one. No text, and nobody's name.
    KeyValueTableArray GetFlagged(Transaction& transaction, int64_t beforeId, int64_t limit) const;

    // The same for one conversation; empty when there is no such one, or nobody
    // flagged it.
    KeyValueTable GetFlaggedConversation(Transaction& transaction, int64_t conversationId) const;

    // ---- Went wrong: conversations with a row in
    // assistant_conversation_troubles, or a thumbs-down this admin may know of.
    // They may when the studio shares flagged conversations (`sharesFlagged`),
    // or when it's in a conversation of their own. ----

    // Newest first, at most `limit`, starting after the one with id `beforeId`
    // (0: from the newest). id, tier, created_us, last_message_us, `troubles`
    // (the kAssistantTrouble* it has, joined with commas, in the order they
    // first happened), `flags` (how many thumbs-downs they may know of) and
    // `readable` ("t" or "f"). No text, and nobody's name or id.
    KeyValueTableArray GetTroubled(Transaction& transaction, int64_t adminId, bool sharesFlagged,
        int64_t beforeId, int64_t limit) const;

    // The same for one conversation this admin may read: their own, or a flagged
    // one while the studio shares those. Empty for any other, just as for one
    // that isn't there.
    KeyValueTable GetReadableConversation(Transaction& transaction, int64_t adminId,
        bool sharesFlagged, int64_t conversationId) const;

    // The replies in these conversations that may call a tool, oldest first:
    // conversation_id and content_json. By the block's type in the text, so the
    // caller reads the blocks.
    KeyValueTableArray GetRepliesWithCalls(
        Transaction& transaction, const std::vector<int64_t>& conversationIds) const;

    // tool_name: every tool of the site that has been used or offered on a card.
    // A model can call a name it made up, from someone's words; that isn't here.
    KeyValueTableArray GetToolNames(Transaction& transaction) const;

    // ---- What was asked before ----

    // What this person (or visitor, as AskerIdOfVisitor writes them) has typed
    // since `sinceUs`, in any of their conversations, newest first:
    // conversation_id and display_text.
    KeyValueTableArray GetWordsSince(
        Transaction& transaction, int64_t askerId, int64_t sinceUs) const;

    // ---- The turn being answered ----

    // The conversation whose turn the person is waiting on, or 0. There is one
    // at most; one left behind by a server that stopped is older.
    int64_t GetAnsweringConversation(Transaction& transaction, int64_t personId) const;

    // The replies whose content names this tool in the same person's conversations begun
    // before this one, oldest first. A message sent to a conversation that is over
    // starts another, so what it answers can be in an earlier one.
    KeyValueTableArray GetEarlierRepliesCalling(
        Transaction& transaction, int64_t conversationId, std::string_view toolName) const;

    // The card of this tool the person has just confirmed and that is running
    // now. Empty when there is none.
    KeyValueTable GetConfirmedAction(
        Transaction& transaction, int64_t conversationId, std::string_view toolName) const;
};

}  // namespace TableHelpers
