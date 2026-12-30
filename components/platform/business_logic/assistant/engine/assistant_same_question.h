#pragma once

#include <string_view>

namespace Assistant {

// Whether someone who wrote `before` and then `now` is asking the same thing
// again, worked out from the words alone: case, punctuation, order and words that
// say nothing ("can you", "please", "the") don't count. Up to a quarter of the
// longer one's words may be new, so "Caleb is a massage therapist. You can't look
// up his availability?" is "Can you show me Caleb's massage availability?" again,
// but another day, room or name is another question.
//
// What people often repeat without asking anything ("Yes", "Main Gym") is never
// the same question. The list of words is English: in another language only
// nearly the same words match.
bool SameQuestion(std::string_view before, std::string_view now);

}  // namespace Assistant
