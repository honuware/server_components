#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "util/claude/claude_messages.h"

namespace Assistant {

// A second look at an answer before the person reads it (Making the AI Helpdesk
// Useful, 7.7). The model that wrote an answer is a poor judge of it, so this asks
// in a request of its own, without the house rules or the tools' descriptions:
// here is the record of what was asked, looked up and returned, and here is the
// answer; what in the answer doesn't hold?

// The newest part of a record that a second look reads. Half the record is the
// most a single tool's result takes.
inline constexpr size_t kLongestRecordBytes = 60'000;

struct SecondLook {
    std::string studioName;
    // What the model knew before the chat: the site's own text, not the rules.
    std::string knowledge;
    std::vector<std::string> toolNames;
    // The conversation so far, without the answer's own message when it has no
    // calls.
    std::vector<Claude::Message> messages;
    // The card the person gets with the answer, as JSON; empty for none.
    std::string card;
    std::string answer;
};

// The conversation as plain lines: who wrote or called what, and what came back.
// The model's thinking isn't in it. Past `longest` bytes the oldest lines go.
std::string RecordText(
    const std::vector<Claude::Message>& messages, size_t longest = kLongestRecordBytes);

Claude::MessagesRequest SecondLookRequest(const SecondLook& look);

// The statements that don't hold: the reply's lines that end with "WRONG" or
// "NOT SAID". The verdict comes last: written first, it was often taken back by the
// rest of its line. Lines that end with "HOLDS" aren't faults.
std::vector<std::string> NotHeld(std::string_view reply);

// What the model that wrote the answer is told. It's in a user message, so it says
// whose words it is.
std::string PutRightText(const std::vector<std::string>& notHeld);

}  // namespace Assistant
