#include "password_policy.h"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <system_error>
#include <utility>

#include "business_logic/auth/common_passwords.h"
#include "sql_util/table_helpers/people.h"
#include "util/secrets/secret_keys.h"

namespace Auth {

namespace {

// A name or address shorter than this blocks nothing: "Al" is in too many words.
constexpr std::size_t kShortestNameThatCounts = 4;

// The text's code points. A byte that isn't valid UTF-8 counts as a character of
// its own, so no text is shorter here than it looks.
std::u32string CodePoints(std::string_view text) {
    std::u32string points;
    points.reserve(text.size());
    for (std::size_t i = 0; i < text.size();) {
        const auto byteAt = [&](std::size_t at) {
            return static_cast<unsigned char>(text[at]);
        };
        const unsigned char first = byteAt(i);
        const std::size_t length =
            first < 0x80 ? 1 :
            first >= 0xC2 && first < 0xE0 ? 2 :
            first >= 0xE0 && first < 0xF0 ? 3 :
            first >= 0xF0 && first < 0xF5 ? 4 : 0;
        bool valid = length > 0 && i + length <= text.size();
        char32_t point = length <= 1 ? first : first & (0x7F >> length);
        for (std::size_t j = 1; valid && j < length; ++j) {
            valid = (byteAt(i + j) & 0xC0) == 0x80;
            point = (point << 6) | (byteAt(i + j) & 0x3F);
        }
        points += valid ? point : static_cast<char32_t>(first);
        i += valid ? length : 1;
    }
    return points;
}

// A run of capitals whose small letters are all as far from them: every `step`th
// character from `first` to `last`.
struct CapitalRun {
    char32_t first;
    char32_t last;
    char32_t step;
    std::int32_t toSmall;
};

// Every capital that Unicode 15.0 gives a small letter, in order, in the blocks of
// the alphabets names here are likely to be written in: Latin with its accents (up
// to U+024F, and U+1E00 to U+1EFF), Greek (U+0370 to U+03FF, and U+1F00 to U+1FFF)
// and Cyrillic (U+0400 to U+052F).
constexpr CapitalRun kCapitals[] = {
    { 0x41, 0x5A, 1, 32 }, { 0xC0, 0xD6, 1, 32 }, { 0xD8, 0xDE, 1, 32 },
    { 0x100, 0x12E, 2, 1 }, { 0x130, 0x130, 1, -199 }, { 0x132, 0x136, 2, 1 },
    { 0x139, 0x147, 2, 1 }, { 0x14A, 0x176, 2, 1 }, { 0x178, 0x178, 1, -121 },
    { 0x179, 0x17D, 2, 1 }, { 0x181, 0x181, 1, 210 }, { 0x182, 0x184, 2, 1 },
    { 0x186, 0x186, 1, 206 }, { 0x187, 0x187, 1, 1 }, { 0x189, 0x18A, 1, 205 },
    { 0x18B, 0x18B, 1, 1 }, { 0x18E, 0x18E, 1, 79 }, { 0x18F, 0x18F, 1, 202 },
    { 0x190, 0x190, 1, 203 }, { 0x191, 0x191, 1, 1 }, { 0x193, 0x193, 1, 205 },
    { 0x194, 0x194, 1, 207 }, { 0x196, 0x196, 1, 211 }, { 0x197, 0x197, 1, 209 },
    { 0x198, 0x198, 1, 1 }, { 0x19C, 0x19C, 1, 211 }, { 0x19D, 0x19D, 1, 213 },
    { 0x19F, 0x19F, 1, 214 }, { 0x1A0, 0x1A4, 2, 1 }, { 0x1A6, 0x1A6, 1, 218 },
    { 0x1A7, 0x1A7, 1, 1 }, { 0x1A9, 0x1A9, 1, 218 }, { 0x1AC, 0x1AC, 1, 1 },
    { 0x1AE, 0x1AE, 1, 218 }, { 0x1AF, 0x1AF, 1, 1 }, { 0x1B1, 0x1B2, 1, 217 },
    { 0x1B3, 0x1B5, 2, 1 }, { 0x1B7, 0x1B7, 1, 219 }, { 0x1B8, 0x1B8, 1, 1 },
    { 0x1BC, 0x1BC, 1, 1 }, { 0x1C4, 0x1C4, 1, 2 }, { 0x1C5, 0x1C5, 1, 1 },
    { 0x1C7, 0x1C7, 1, 2 }, { 0x1C8, 0x1C8, 1, 1 }, { 0x1CA, 0x1CA, 1, 2 },
    { 0x1CB, 0x1DB, 2, 1 }, { 0x1DE, 0x1EE, 2, 1 }, { 0x1F1, 0x1F1, 1, 2 },
    { 0x1F2, 0x1F4, 2, 1 }, { 0x1F6, 0x1F6, 1, -97 }, { 0x1F7, 0x1F7, 1, -56 },
    { 0x1F8, 0x21E, 2, 1 }, { 0x220, 0x220, 1, -130 }, { 0x222, 0x232, 2, 1 },
    { 0x23A, 0x23A, 1, 10795 }, { 0x23B, 0x23B, 1, 1 }, { 0x23D, 0x23D, 1, -163 },
    { 0x23E, 0x23E, 1, 10792 }, { 0x241, 0x241, 1, 1 }, { 0x243, 0x243, 1, -195 },
    { 0x244, 0x244, 1, 69 }, { 0x245, 0x245, 1, 71 }, { 0x246, 0x24E, 2, 1 },
    { 0x370, 0x372, 2, 1 }, { 0x376, 0x376, 1, 1 }, { 0x37F, 0x37F, 1, 116 },
    { 0x386, 0x386, 1, 38 }, { 0x388, 0x38A, 1, 37 }, { 0x38C, 0x38C, 1, 64 },
    { 0x38E, 0x38F, 1, 63 }, { 0x391, 0x3A1, 1, 32 }, { 0x3A3, 0x3AB, 1, 32 },
    { 0x3CF, 0x3CF, 1, 8 }, { 0x3D8, 0x3EE, 2, 1 }, { 0x3F4, 0x3F4, 1, -60 },
    { 0x3F7, 0x3F7, 1, 1 }, { 0x3F9, 0x3F9, 1, -7 }, { 0x3FA, 0x3FA, 1, 1 },
    { 0x3FD, 0x3FF, 1, -130 }, { 0x400, 0x40F, 1, 80 }, { 0x410, 0x42F, 1, 32 },
    { 0x460, 0x480, 2, 1 }, { 0x48A, 0x4BE, 2, 1 }, { 0x4C0, 0x4C0, 1, 15 },
    { 0x4C1, 0x4CD, 2, 1 }, { 0x4D0, 0x52E, 2, 1 }, { 0x1E00, 0x1E94, 2, 1 },
    { 0x1E9E, 0x1E9E, 1, -7615 }, { 0x1EA0, 0x1EFE, 2, 1 }, { 0x1F08, 0x1F0F, 1, -8 },
    { 0x1F18, 0x1F1D, 1, -8 }, { 0x1F28, 0x1F2F, 1, -8 }, { 0x1F38, 0x1F3F, 1, -8 },
    { 0x1F48, 0x1F4D, 1, -8 }, { 0x1F59, 0x1F5F, 2, -8 }, { 0x1F68, 0x1F6F, 1, -8 },
    { 0x1F88, 0x1F8F, 1, -8 }, { 0x1F98, 0x1F9F, 1, -8 }, { 0x1FA8, 0x1FAF, 1, -8 },
    { 0x1FB8, 0x1FB9, 1, -8 }, { 0x1FBA, 0x1FBB, 1, -74 }, { 0x1FBC, 0x1FBC, 1, -9 },
    { 0x1FC8, 0x1FCB, 1, -86 }, { 0x1FCC, 0x1FCC, 1, -9 }, { 0x1FD8, 0x1FD9, 1, -8 },
    { 0x1FDA, 0x1FDB, 1, -100 }, { 0x1FE8, 0x1FE9, 1, -8 }, { 0x1FEA, 0x1FEB, 1, -112 },
    { 0x1FEC, 0x1FEC, 1, -7 }, { 0x1FF8, 0x1FF9, 1, -128 }, { 0x1FFA, 0x1FFB, 1, -126 },
    { 0x1FFC, 0x1FFC, 1, -9 },
};

// Lower case for the alphabets above. Not towlower, which depends on the machine's
// locale.
char32_t LowerCase(char32_t c) {
    const auto after = std::upper_bound(std::begin(kCapitals), std::end(kCapitals), c,
        [](char32_t point, const CapitalRun& run) { return point < run.first; });
    if (after == std::begin(kCapitals)) return c;
    const CapitalRun& run = *std::prev(after);
    if (c > run.last || (c - run.first) % run.step != 0) return c;
    return static_cast<char32_t>(static_cast<std::int32_t>(c) + run.toSmall);
}

std::u32string LowerCase(std::u32string text) {
    std::transform(text.begin(), text.end(), text.begin(),
        [](char32_t c) { return LowerCase(c); });
    return text;
}

// A small letter whose capital is also another small letter's, and that other one,
// which LowerCase gives for the capital.
struct SharedCapital {
    char32_t small;
    char32_t usualSmall;
};

// Every one that Unicode 15.0 has in the blocks of kCapitals: the Turkish dotless i,
// whose capital is the plain I, the Greek sigma that ends a word, and old or
// mathematical ways to write a letter.
constexpr SharedCapital kSharedCapitals[] = {
    { 0xB5, 0x3BC }, { 0x131, U'i' }, { 0x17F, U's' }, { 0x3C2, 0x3C3 },
    { 0x3D0, 0x3B2 }, { 0x3D1, 0x3B8 }, { 0x3D5, 0x3C6 }, { 0x3D6, 0x3C0 },
    { 0x3F0, 0x3BA }, { 0x3F1, 0x3C1 }, { 0x3F5, 0x3B5 }, { 0x1E9B, 0x1E61 },
    { 0x1FBE, 0x3B9 },
};

// For looking for a name whatever its case: small letters that have the one capital
// count as the same letter, and the German sharp s (U+00DF) as the SS it is in
// capitals.
std::u32string ForFindingANameIn(const std::u32string& text) {
    std::u32string points;
    points.reserve(text.size());
    for (char32_t c : LowerCase(text)) {
        if (c == 0xDF) {
            points += U"ss";
            continue;
        }
        for (const SharedCapital& shared : kSharedCapitals) {
            if (c == shared.small) c = shared.usualSmall;
        }
        points += c;
    }
    return points;
}

// The password as the common list writes it. Everything on the list is ASCII, so
// a password with anything else in it isn't there: "" then, which isn't either.
std::string ForTheCommonList(const std::u32string& lowerCasePassword) {
    std::string text;
    for (char32_t c : lowerCasePassword) {
        if (c >= 0x80) return {};
        text += static_cast<char>(c);
    }
    return text;
}

bool IsDigit(char32_t c) { return c >= U'0' && c <= U'9'; }

// Punctuation, signs, spaces and emoji.
bool IsSymbol(char32_t c) {
    if (c < 0x80) {
        const char32_t lower = LowerCase(c);
        return !IsDigit(c) && !(lower >= U'a' && lower <= U'z');
    }
    return (c >= 0xA0 && c <= 0xBF && c != 0xAA && c != 0xB5 && c != 0xBA)
        || c == 0xD7 || c == 0xF7
        || (c >= 0x2000 && c <= 0x2BFF)
        || (c >= 0x3000 && c <= 0x303F)
        || (c >= 0x1F000 && c <= 0x1FAFF);
}

bool HasMix(const std::u32string& password) {
    const auto any = [&](auto&& test) {
        return std::any_of(password.begin(), password.end(), test);
    };
    return any([](char32_t c) { return LowerCase(c) != c; }) && any(IsDigit) && any(IsSymbol);
}

std::string TooShortSentence(std::int64_t minLength) {
    return "Use at least " + std::to_string(minLength)
        + (minLength == 1 ? " character." : " characters.")
        + " Three or four random words work well.";
}

bool ReadSwitch(const KeyValueTable& stored, std::string_view key, bool byDefault) {
    const auto found = stored.find(std::string(key));
    if (found == stored.end()) return byDefault;
    if (found->second == "true") return true;
    if (found->second == "false") return false;
    return byDefault;
}

}  // namespace

PasswordRules LoadPasswordRules(
    Transaction& transaction, const Secrets::SecretsHelperPtr& secrets) {
    PasswordRules rules;
    const KeyValueTable stored = secrets->LookupStoredSecrets(transaction, {
        Secrets::kAuthPasswordMinLength,
        Secrets::kAuthPasswordCheckLeaked,
        Secrets::kAuthPasswordRequireMix });
    if (const auto found = stored.find(std::string(Secrets::kAuthPasswordMinLength));
        found != stored.end()) {
        const std::string& text = found->second;
        const char* const end = text.data() + text.size();
        std::int64_t length = 0;
        const auto parsed = std::from_chars(text.data(), end, length);
        if (parsed.ec == std::errc() && parsed.ptr == end
            && length >= 1 && length <= PasswordRules::kMaxLength) {
            rules.minLength = length;
        }
    }
    rules.checkLeaked =
        ReadSwitch(stored, Secrets::kAuthPasswordCheckLeaked, rules.checkLeaked);
    rules.requireMix =
        ReadSwitch(stored, Secrets::kAuthPasswordRequireMix, rules.requireMix);
    return rules;
}

PasswordPolicy::PasswordPolicy(
    PasswordRules rules, LeakedPasswordCheckerPtr leakedPasswordChecker)
    : rules_(rules), leakedPasswordChecker_(std::move(leakedPasswordChecker)) {}

std::optional<PasswordProblem> PasswordPolicy::Check(
    std::string_view password, const PersonInfo& person) const {
    const std::u32string points = CodePoints(password);
    const auto length = static_cast<std::int64_t>(points.size());
    if (length < rules_.minLength) {
        return PasswordProblem{
            std::string(kPasswordTooShort), TooShortSentence(rules_.minLength) };
    }
    if (length > PasswordRules::kMaxLength) {
        return PasswordProblem{
            std::string(kPasswordTooLong),
            "Use at most " + std::to_string(PasswordRules::kMaxLength) + " characters." };
    }
    if (IsCommonPassword(ForTheCommonList(LowerCase(points)))) {
        return PasswordProblem{
            std::string(kPasswordCommon),
            "That's one of the most common passwords. Please choose another." };
    }
    if (auto problem = CheckName(password, person)) {
        return problem;
    }
    if (rules_.requireMix && !HasMix(points)) {
        return PasswordProblem{
            std::string(kPasswordNeedsMix),
            "Use an upper-case letter, a number and a symbol." };
    }
    if (rules_.checkLeaked && leakedPasswordChecker_
        && leakedPasswordChecker_->IsLeaked(password)) {
        return PasswordProblem{
            std::string(kPasswordLeaked),
            "That password has appeared in a data leak elsewhere. Please choose another." };
    }
    return std::nullopt;
}

std::optional<PasswordProblem> PasswordPolicy::CheckName(
    std::string_view password, const PersonInfo& person) {
    const std::u32string toSearch = ForFindingANameIn(CodePoints(password));
    // Without the spaces around it, as an account keeps it.
    const std::string email = TableHelpers::NormalizePersonEmail(person.email);
    const std::string firstName = StringTrim(person.firstName);
    const std::string lastName = StringTrim(person.lastName);
    for (std::string_view part : {
             std::string_view(email),
             std::string_view(email).substr(0, email.find('@')),
             std::string_view(firstName),
             std::string_view(lastName) }) {
        const std::u32string name = CodePoints(part);
        if (name.size() >= kShortestNameThatCounts
            && toSearch.find(ForFindingANameIn(name)) != std::u32string::npos) {
            return PasswordProblem{
                std::string(kPasswordContainsName),
                "Don't use your name or email address in your password." };
        }
    }
    return std::nullopt;
}

}  // namespace Auth
