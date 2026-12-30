#include "business_logic/assistant/engine/assistant_same_question.h"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <iterator>
#include <set>
#include <string>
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
    "what", "whats", "which", "will", "with", "wont", "would", "wouldnt", "yes", "you", "your", "youre",
};

// Before what a question or a request begins with.
const std::set<std::string, std::less<>> kGreetings = {
    "and", "hello", "hey", "hi", "ok", "okay", "please", "so",
};

const std::set<std::string, std::less<>> kAsks = {
    "add", "are", "book", "can", "cancel", "change", "could", "create", "did", "do", "does", "find",
    "give", "how", "is", "list", "look", "make", "move", "open", "show", "tell", "what", "whats",
    "when", "where", "which", "who", "whos", "why", "will", "would",
};

// In lower case (English letters only), without punctuation or a possessive "'s".
Words WordsOf(std::string_view text) {
    Words words;
    std::string word;
    bool possessive = false;  // an apostrophe, then an s, and nothing after yet
    bool apostrophe = false;  // the last character was one
    const auto end = [&] {
        if (possessive) word.pop_back();
        if (!word.empty()) words.push_back(word);
        word.clear();
        possessive = apostrophe = false;
    };
    for (size_t i = 0; i < text.size(); ++i) {
        const std::string_view three = text.substr(i, 3);
        if (text[i] == '\'' || three == "\xE2\x80\x98" || three == "\xE2\x80\x99") {
            if (text[i] != '\'') i += 2;
            apostrophe = !word.empty();
            possessive = false;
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

// The ones that say what it's about, sorted; one written twice is there twice.
Words Telling(const Words& words) {
    Words telling;
    std::copy_if(words.begin(), words.end(), std::back_inserter(telling),
        [](const std::string& word) { return kSaysNothing.count(word) == 0; });
    std::sort(telling.begin(), telling.end());
    return telling;
}

bool HasQuestionMark(std::string_view text) {
    return text.find('?') != std::string_view::npos;
}

bool Asks(std::string_view text, const Words& words) {
    const auto first = std::find_if(words.begin(), words.end(),
        [](const std::string& word) { return kGreetings.count(word) == 0; });
    return HasQuestionMark(text) || (first != words.end() && kAsks.count(*first) > 0);
}

}  // namespace

bool SameQuestion(std::string_view before, std::string_view now) {
    const Words beforeWords = WordsOf(before);
    const Words nowWords = WordsOf(now);
    Words shorter = Telling(beforeWords);
    Words longer = Telling(nowWords);
    if (shorter.size() > longer.size()) std::swap(shorter, longer);
    if (shorter.empty() || shorter.size() * 4 < longer.size() * 3
        || !std::includes(longer.begin(), longer.end(), shorter.begin(), shorter.end())) {
        return false;
    }
    // One or two words may be an answer to the helpdesk's own question.
    if (shorter.size() >= 3 || (HasQuestionMark(before) && HasQuestionMark(now))) return true;
    return shorter.size() == 2 && Asks(before, beforeWords) && Asks(now, nowWords);
}

}  // namespace Assistant
