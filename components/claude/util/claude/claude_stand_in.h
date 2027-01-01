#pragma once

#include <cstddef>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <string_view>
#include <vector>

#include "util/claude/claude_client.h"

namespace Claude {

// Models that aren't: no network, no cost, the same answers every run. Their
// responses are built as the API's JSON and read by ParseResponse, so the code
// that uses them runs exactly as it does with the real one.

// For tests: plays the replies it was given, in order, and keeps each request.
class ScriptedClaude : public ClaudeClient {
public:
    void QueueText(std::string_view text);
    // One reply that calls one tool.
    void QueueToolUse(
        std::string_view id, std::string_view name, std::string_view inputJson = "{}");
    // One reply with these blocks (a JSON array) and this stop_reason.
    void QueueBlocks(std::string_view contentJson, std::string_view stopReason);
    // One whole API response, as JSON. Throws std::invalid_argument when it isn't
    // one.
    void QueueResponse(std::string_view responseJson);
    void QueueFailure(Failure failure, int statusCode = 0);

    // With nothing left to play: Failure::BadResponse.
    SendResult Send(const MessagesRequest& request) override;

    // As a source without tool search; it has it unless told otherwise.
    void SetOffersToolSearch(bool offers) { offersToolSearch_ = offers; }
    bool OffersToolSearch() const override { return offersToolSearch_; }
    // As one that has tool search but can't load a tool later on.
    void SetOffersToolChanges(bool offers) { offersToolChanges_ = offers; }
    bool OffersToolChanges() const override { return offersToolSearch_ && offersToolChanges_; }

    std::vector<MessagesRequest> GetRequests() const;
    size_t RepliesLeft() const;

private:
    mutable std::mutex mutex_;
    std::queue<SendResult> replies_;
    std::vector<MessagesRequest> requests_;
    bool offersToolSearch_ = true;
    bool offersToolChanges_ = true;
};

// For walkthroughs: answers from a JSON file of rules.
//
//   {"rules": [
//     {"when": "\\bopenings?\\b",
//      "steps": [
//        {"tool": "services_find", "input": {"text": "massage"}},
//        {"tool": "services_find_openings",
//         "input": {"product_id": "{{services_find.services.0.product_id}}"}},
//        {"text": "Here are {{services_find.services.0.name}} times."}
//      ]}],
//    "otherwise": "I can only help with this website."}
//
// The first rule whose `when` (a regular expression, any case, found anywhere)
// matches the person's latest words is used. Its steps are played one a request:
// tool calls, then a text that ends the turn. A step's {{...}} is filled with:
//   {{tool.path.0.name}}  that tool's latest result since the person spoke, at
//                         that path; {{tool}} is the whole of it;
//   {{name.path.0.name}}  the same, from the step with "as": "name", for a rule
//                         that calls one tool twice;
//   {{match.1}}           what the pattern's first group matched;
//   {{date.today}}, {{date.tomorrow}}, {{date.tuesday}}
//                         a date such as 2026-12-29, the weekday being the next
//                         one after today, by Util::NowUs() in UTC;
//   {{text.tool.path}}    any of these as text, for an input that takes only text;
//   {{tool.a|tool.b}}     the first of these that has a value, for a tool that
//                         answers in more than one way.
// A placeholder that is a whole JSON string keeps its value's type, so a number
// stays a number. When a tool answers with an error or a refusal, the person
// cancels its card, or a placeholder has no value, the reply says so and the turn
// ends.
//
// A step whose tool the request defers ("defer_loading": true) is searched for
// first, as Claude would: the reply has the search and what it found ahead of
// the call, unless an earlier reply in the conversation found the tool already or
// a system message loaded it (tool_addition).
//
// A request with system text but no tools can't be answered with a call. Where a rule would make
// one, the reply is the names of all the rule's tools, one a line, which is what a
// request that asks which tools some words need is after.
class RulesClaude : public ClaudeClient {
public:
    // Throws std::runtime_error, saying what's wrong, for rules it can't play.
    explicit RulesClaude(std::string_view rulesJson);
    ~RulesClaude() override;

    SendResult Send(const MessagesRequest& request) override;

private:
    struct Rules;
    std::unique_ptr<const Rules> rules_;
};

// The rules the assistant's walkthrough plays (Adding an AI Helpdesk, P7.4).
std::string_view BuiltInRules();

// HONUWARE_ASSISTANT_STAND_IN: "rules" for BuiltInRules(), or the path of a file
// of rules. Throws std::runtime_error when the file can't be read or is wrong.
ClaudeClientPtr MakeStandInFromSetting(const std::string& setting);

}  // namespace Claude
