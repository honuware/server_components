#pragma once

#include <string_view>

namespace Assistant {

// Whether someone who wrote `before` and then `now` is asking the same thing
// again, worked out from the words alone: case, punctuation and words that say
// nothing ("can you", "please", "the") don't count, nor does the order, unless it's
// from one thing to another. A question of only such words ("What's on?") is the
// same one word for word.
//
// Another day, room or name is another question, also when it's only added:
// "When is yoga?" and then "When is yoga on Saturday?" is a chat that goes on. Up
// to a quarter of the longer one's words may be new only where they say what
// something is, so "Caleb is a massage therapist. You can't look up his
// availability?" is "Can you show me Caleb's massage availability?" again.
//
// What people often repeat without asking anything ("Yes", "Main Gym", "Book it")
// is never the same question. The lists of words are English: in another language
// only the same words match.
bool SameQuestion(std::string_view before, std::string_view now);

}  // namespace Assistant
