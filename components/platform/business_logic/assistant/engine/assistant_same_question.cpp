#include "business_logic/assistant/engine/assistant_same_question.h"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <iterator>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace Assistant {

namespace {

using Words = std::vector<std::string>;

// "out", "off", "not", "when", "where", "who", "why" and "how" stay in: they
// change what is asked.
const std::set<std::string, std::less<>> kSaysNothing = {
    "a", "about", "again", "am", "an", "and", "any", "are", "as", "at", "be", "been", "but", "by",
    "can", "cannot", "cant", "could", "couldnt", "did", "do", "does", "find", "for", "from", "get",
    "give", "had", "has", "have", "he", "hello", "help", "her", "hey", "hi", "him", "his", "i", "id",
    "if", "im", "in", "is", "it", "its", "ive", "just", "know", "let", "like", "look", "me", "my",
    "need", "no", "now", "of", "ok", "okay", "on", "or", "our", "please", "see", "she", "should",
    "show", "so", "some", "still", "tell", "than", "thank", "thanks", "that", "the", "their", "them",
    "then", "there", "these", "they", "this", "those", "to", "up", "us", "want", "was", "we", "were",
    "what", "which", "will", "with", "wont", "would", "wouldnt", "yes", "you", "your", "youre",
};

// Before what a question or a request begins with.
const std::set<std::string, std::less<>> kGreetings = {
    "and", "hello", "hey", "hi", "ok", "okay", "please", "so",
};

const std::set<std::string, std::less<>> kAsks = {
    "add", "are", "book", "can", "cancel", "change", "could", "create", "did", "do", "does", "find",
    "give", "how", "is", "list", "look", "make", "move", "open", "show", "tell", "what",
    "when", "where", "which", "who", "why", "will", "would",
};

// Between two things that can't change places: "from Monday to Tuesday".
const std::set<std::string, std::less<>> kOneToAnother = {
    "after", "before", "for", "from", "instead", "into", "than", "to", "until", "with",
};

// These ask for another time wherever they are, as a number does.
const std::set<std::string, std::less<>> kWhen = {
    "monday", "tuesday", "wednesday", "thursday", "friday", "saturday", "sunday", "mondays",
    "tuesdays", "wednesdays", "thursdays", "fridays", "saturdays", "sundays", "weekday", "weekdays",
    "weekend", "weekends", "today", "tomorrow", "tonight", "morning", "mornings", "noon", "afternoon",
    "afternoons", "evening", "evenings", "daily", "weekly", "monthly", "january", "february", "march",
    "april", "may", "june", "july", "august", "september", "october", "november", "december",
};

// In lower case (English letters only), without punctuation or a possessive "'s".
// "Whats" is what people write for "what's".
Words WordsOf(std::string_view text) {
    Words words;
    std::string word;
    bool possessive = false;  // an apostrophe, then an s, and nothing after yet
    bool apostrophe = false;  // the last character was one
    const auto end = [&] {
        if (possessive || word == "whats" || word == "whos") word.pop_back();
        if (!word.empty()) words.push_back(word);
        word.clear();
        possessive = apostrophe = false;
    };
    for (size_t i = 0; i < text.size(); ++i) {
        const std::string_view three = text.substr(i, 3);
        if (text[i] == '\'' || three == "\xE2\x80\x98" || three == "\xE2\x80\x99") {
            if (text[i] != '\'') i += 2;
            apostrophe = true;
            continue;
        }
        if (three.starts_with("\xE2\x80")) {  // dashes, curly quotes, an ellipsis
            i += 2;
            end();
            continue;
        }
        if (text[i] == '\xC2') {  // ¡, ¿, «, a space that doesn't break
            ++i;
            end();
            continue;
        }
        const char c = text[i] >= 'A' && text[i] <= 'Z' ? static_cast<char>(text[i] - 'A' + 'a') : text[i];
        const bool other = (static_cast<unsigned char>(c) & 0x80) != 0;  // a letter that isn't English
        if (!other && !(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9')) {
            end();
            continue;
        }
        word += c;
        possessive = apostrophe && c == 's';
        apostrophe = false;
    }
    end();
    return words;
}

bool SaysNothing(const std::string& word) {
    return kSaysNothing.count(word) > 0;
}

// The ones that say what it's about, in order; one written twice is there twice.
Words Telling(const Words& words) {
    Words telling;
    std::copy_if(words.begin(), words.end(), std::back_inserter(telling),
        [](const std::string& word) { return !SaysNothing(word); });
    return telling;
}

Words Sorted(Words words) {
    std::sort(words.begin(), words.end());
    return words;
}

bool HasQuestionMark(std::string_view text) {
    return text.find('?') != std::string_view::npos;
}

Words WithoutGreeting(const Words& words) {
    return Words(std::find_if(words.begin(), words.end(),
        [](const std::string& word) { return kGreetings.count(word) == 0; }), words.end());
}

bool Asks(std::string_view text, const Words& words) {
    if (HasQuestionMark(text)) return true;
    const Words rest = WithoutGreeting(words);
    return !rest.empty() && kAsks.count(rest.front()) > 0;
}

// Each with the mark it ends with.
std::vector<std::string_view> Sentences(std::string_view text) {
    std::vector<std::string_view> sentences;
    size_t start = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        const bool mark = text[i] == '.' || text[i] == '!' || text[i] == '?';
        const bool last = i + 1 == text.size() || text[i + 1] == ' ' || text[i + 1] == '\n'
            || text[i + 1] == '\r';
        if (text[i] == '\n' || (mark && last)) {
            sentences.push_back(text.substr(start, i + 1 - start));
            start = i + 1;
        }
    }
    sentences.push_back(text.substr(start));
    return sentences;
}

bool SaysWhen(const std::string& word) {
    return kWhen.count(word) > 0
        || std::any_of(word.begin(), word.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// What someone or something is said to be: "massage" and "therapist" in "Caleb is a
// massage therapist." Not in a question, and not when more is said after it, as
// in "Yoga is a class on Saturday."
Words Descriptions(std::string_view text) {
    Words descriptions;
    for (std::string_view sentence : Sentences(text)) {
        const Words words = WordsOf(sentence);
        if (Asks(sentence, words)) continue;
        const auto article = std::find_if(words.begin(), words.end(),
            [](const std::string& word) { return word == "a" || word == "an"; });
        // "Caleb's a" has lost its "is".
        const auto before = article - words.begin();
        if (article == words.end() || before == 0
            || (before != 1 && words[before - 1] != "is" && words[before - 1] != "are")
            || std::any_of(article + 1, words.end(),
                [](const std::string& word) { return SaysNothing(word) || SaysWhen(word); })) {
            continue;
        }
        descriptions.insert(descriptions.end(), article + 1, words.end());
    }
    return Sorted(std::move(descriptions));
}

// Whether the longer one asks no more than the shorter one: up to a quarter of its
// words may be new, and those only say what something is.
bool AddsNothing(const Words& shorter, const Words& longer, std::string_view longerText) {
    if (shorter.size() * 4 < longer.size() * 3) return false;
    const Words few = Sorted(shorter);
    const Words many = Sorted(longer);
    if (!std::includes(many.begin(), many.end(), few.begin(), few.end())) return false;
    Words added;
    std::set_difference(many.begin(), many.end(), few.begin(), few.end(), std::back_inserter(added));
    const Words descriptions = Descriptions(longerText);
    return std::includes(descriptions.begin(), descriptions.end(), added.begin(), added.end());
}

bool OrderMatters(const Words& words) {
    return std::any_of(words.begin(), words.end(),
        [](const std::string& word) { return kOneToAnother.count(word) > 0; });
}

// Whether the words of `shorter` come in the same order in `longer`.
bool InOrder(const Words& shorter, const Words& longer) {
    auto next = shorter.begin();
    for (const std::string& word : longer) {
        if (next != shorter.end() && *next == word) ++next;
    }
    return next == shorter.end();
}

}  // namespace

bool SameQuestion(std::string_view before, std::string_view now) {
    const Words beforeWords = WordsOf(before);
    const Words nowWords = WordsOf(now);
    const bool bothAsk = Asks(before, beforeWords) && Asks(now, nowWords);
    const Words beforeTelling = Telling(beforeWords);
    const Words nowTelling = Telling(nowWords);
    if (beforeTelling.empty() && nowTelling.empty()) {
        // "What's on?" has only its common words to go by, so all of them count.
        // One alone ("Yes?") asks nothing.
        const Words words = WithoutGreeting(beforeWords);
        return bothAsk && words.size() >= 2 && words == WithoutGreeting(nowWords);
    }
    const bool nowIsLonger = nowTelling.size() >= beforeTelling.size();
    const Words& shorter = nowIsLonger ? beforeTelling : nowTelling;
    const Words& longer = nowIsLonger ? nowTelling : beforeTelling;
    if (shorter.empty() || !AddsNothing(shorter, longer, nowIsLonger ? now : before)) return false;
    if ((OrderMatters(beforeWords) || OrderMatters(nowWords)) && !InOrder(shorter, longer)) return false;
    // One or two words may be an answer to the helpdesk's own question.
    if (shorter.size() >= 3 || (HasQuestionMark(before) && HasQuestionMark(now))) return true;
    // So may "Book it", which has nothing but what to do.
    return bothAsk && (shorter.size() == 2 || kAsks.count(shorter.front()) == 0);
}

}  // namespace Assistant
