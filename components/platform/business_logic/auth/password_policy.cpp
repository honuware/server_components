#include "password_policy.h"

#include <algorithm>
#include <charconv>
#include <cstddef>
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

// Lower case for the alphabets with one that names here are likely to be written
// in: Latin (with its accents), Greek and Cyrillic. Not towlower, which depends on
// the machine's locale.
char32_t LowerCase(char32_t c) {
    if (c >= U'A' && c <= U'Z') return c + 32;
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return c + 32;
    if (c == 0x130) return U'i';
    if (c == 0x178) return 0xFF;
    // Latin Extended-A comes in pairs: the capital is even in some runs and odd
    // in the others.
    if ((c >= 0x100 && c <= 0x137) || (c >= 0x14A && c <= 0x177)) return c | 1;
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E)) return c + (c & 1);
    if (c >= 0x391 && c <= 0x3A9 && c != 0x3A2) return c + 32;
    if (c >= 0x410 && c <= 0x42F) return c + 32;
    if (c >= 0x400 && c <= 0x40F) return c + 80;
    // Vietnamese and other accented Latin letters, in pairs too.
    if ((c >= 0x1E00 && c <= 0x1E95) || (c >= 0x1EA0 && c <= 0x1EFF)) return c | 1;
    return c;
}

std::u32string LowerCase(std::u32string text) {
    std::transform(text.begin(), text.end(), text.begin(),
        [](char32_t c) { return LowerCase(c); });
    return text;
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
    const std::u32string lowerCasePassword = LowerCase(CodePoints(password));
    // Without the spaces around it, as an account keeps it.
    const std::string email = TableHelpers::NormalizePersonEmail(person.email);
    const std::string firstName = StringTrim(person.firstName);
    const std::string lastName = StringTrim(person.lastName);
    for (std::string_view part : {
             std::string_view(email),
             std::string_view(email).substr(0, email.find('@')),
             std::string_view(firstName),
             std::string_view(lastName) }) {
        const std::u32string name = LowerCase(CodePoints(part));
        if (name.size() >= kShortestNameThatCounts
            && lowerCasePassword.find(name) != std::u32string::npos) {
            return PasswordProblem{
                std::string(kPasswordContainsName),
                "Don't use your name or email address in your password." };
        }
    }
    return std::nullopt;
}

}  // namespace Auth
