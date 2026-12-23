#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "util/claude/claude_config.h"

namespace Assistant {

// Helpdesk Phase 12: what a signed-out visitor's helpdesk is told, in place of
// RulesText and AboutPersonText, which are for someone signed in.

// Where a visitor's question goes when the helpdesk isn't sure: a form on a
// public page, such as the contact form. Both empty: it gives the studio's
// contact details instead.
struct VisitorHandOff {
    std::string form;   // a CatalogForm's name
    std::string route;  // the CatalogRoute it is on
};

// The first system block.
std::string VisitorRulesText(std::string_view studioName, const VisitorHandOff& handOff);

// The start of every visitor's conversation, in the user's place because the API
// wants one there first.
std::string VisitorOpeningText();

// Raise it whenever VisitorNoticeText's wording changes: every visitor is then
// asked once more.
inline constexpr int kVisitorNoticeWording = 1;

// The version a visitor's Got it is kept under. It changes with where messages
// are sent too.
int VisitorNoticeVersion(Claude::Source source);

std::string VisitorNoticeText(std::string_view displayName, std::string_view studioName,
    int64_t retentionDays, Claude::Source source);

}  // namespace Assistant
