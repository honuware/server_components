#include "operator_code_check.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

#include "business_logic/auth/auth_helper.h"
#include "business_logic/console/authenticator_code.h"
#include "db_schema/people.h"
#include "sql_util/table_helpers/operator_codes.h"
#include "sql_util/table_helpers/people.h"
#include "util/aws/aws_signature.h"

namespace Console {
namespace {

constexpr size_t kKeyBytes = 20;            // SHA-1's own size, as RFC 4226 advises
constexpr size_t kRecoveryCodeBytes = 10;   // 80 bits: 16 characters of base32
constexpr size_t kRecoveryCodeLength = 16;

std::string RandomBytes(size_t count) {
    const Blob bytes = Auth::AuthHelper().RandomBytes(count);
    return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

int64_t NowUs(Transaction& transaction) {
    return std::stoll(transaction.RunSqlStatementReturningOneValue("SELECT now_us()"));
}

// As it was typed, without spaces and dashes, in capitals.
std::string Plain(std::string_view typed) {
    std::string plain;
    for (const char c : typed) {
        if (c == ' ' || c == '-') continue;
        plain += c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
    }
    return plain;
}

// New codes to show, "ABCD-EFGH-JKLM-NPQR", and the hashes to keep. They are
// random enough that a plain hash of one can't be searched for.
std::vector<std::string> MakeRecoveryCodes(std::vector<std::string>& hashes) {
    std::vector<std::string> codes;
    hashes.clear();
    for (int i = 0; i < kRecoveryCodeCount; ++i) {
        const std::string plain = Base32(RandomBytes(kRecoveryCodeBytes));
        hashes.push_back(Aws::Sha256Hex(plain));
        std::string shown;
        for (size_t at = 0; at < plain.size(); at += 4) {
            shown += (at == 0 ? "" : "-") + plain.substr(at, 4);
        }
        codes.push_back(std::move(shown));
    }
    return codes;
}

}  // namespace

std::chrono::hours ReadConsoleCodeTime(const Util::EnvironmentReader& environment) {
    const std::string value = environment(kConsoleCodeHoursEnvVar).value_or("");
    const bool isShortNumber = !value.empty() && value.size() <= 3 &&
        std::all_of(value.begin(), value.end(), [](char c) { return c >= '0' && c <= '9'; });
    if (!isShortNumber || std::stoi(value) < 1 || std::stoi(value) > 168) {
        return kDefaultConsoleCodeTime;
    }
    return std::chrono::hours(std::stoi(value));
}

OperatorCodeCheck::OperatorCodeCheck(Tenancy::ControlAccess control, std::chrono::hours openFor)
    : control_(std::move(control)), openFor_(openFor) {
    if (!control_.transactionProvider || !control_.secretsAtRest) {
        throw std::invalid_argument("OperatorCodeCheck - needs the control database and its key");
    }
}

OperatorCodeCheck::Status OperatorCodeCheck::GetStatus(
    int64_t personId, std::string_view sessionToken) const {
    Status status;
    control_.transactionProvider->RunInTransaction([&](Transaction& transaction) {
        const TableHelpers::OperatorCodes codes;
        const auto row = codes.Lookup(transaction, personId);
        if (!row) return;
        status.setUp = row->confirmedUs.has_value();
        status.recoveryCodesLeft = static_cast<int>(row->recoveryCodeHashes.size());
        if (row->lockedUntilUs && *row->lockedUntilUs > NowUs(transaction)) {
            status.lockedUntilUs = row->lockedUntilUs;
        }
        status.openUntilUs =
            codes.SessionOpenUntil(transaction, Aws::Sha256Hex(sessionToken), personId);
    });
    return status;
}

std::optional<OperatorCodeCheck::Setup> OperatorCodeCheck::Start(
    int64_t personId, std::string_view account, std::string_view issuer) {
    const std::string key = Base32(RandomBytes(kKeyBytes));
    bool started = false;
    control_.transactionProvider->RunInTransaction([&](Transaction& transaction) {
        started = TableHelpers::OperatorCodes().SetUnconfirmedSecret(
            transaction, personId, control_.secretsAtRest->Encrypt(key));
    });
    if (!started) return std::nullopt;
    return Setup{key, AuthenticatorAddress(key, account, issuer)};
}

OperatorCodeCheck::Answer OperatorCodeCheck::Confirm(
    int64_t personId, std::string_view sessionToken, std::string_view code) {
    return Try(personId, sessionToken, code, /*confirming=*/true);
}

OperatorCodeCheck::Answer OperatorCodeCheck::Check(
    int64_t personId, std::string_view sessionToken, std::string_view code) {
    return Try(personId, sessionToken, code, /*confirming=*/false);
}

OperatorCodeCheck::Answer OperatorCodeCheck::Try(int64_t personId,
    std::string_view sessionToken, std::string_view code, bool confirming) {
    Answer answer;
    control_.transactionProvider->RunInTransaction([&](Transaction& transaction) {
        answer = Answer{};
        TableHelpers::OperatorCodes codes;
        auto row = codes.LookupForUpdate(transaction, personId);
        if (!row || (!confirming && !row->confirmedUs)) {
            answer.outcome = Outcome::NotSetUp;
            return;
        }
        if (confirming && row->confirmedUs) {
            answer.outcome = Outcome::AlreadySetUp;
            return;
        }
        const int64_t nowUs = NowUs(transaction);
        if (row->lockedUntilUs && *row->lockedUntilUs > nowUs) {
            answer.outcome = Outcome::Locked;
            answer.lockedUntilUs = row->lockedUntilUs;
            return;
        }

        const std::string typed = Plain(code);
        const auto key = FromBase32(control_.secretsAtRest->Decrypt(row->secret));
        if (!key || key->empty()) {
            throw std::runtime_error("The operator's authenticator key can't be read");
        }
        bool right = false;
        if (typed.size() == static_cast<size_t>(kCodeDigits)) {
            if (const auto step = MatchingStep(*key, typed, StepAt(nowUs), row->lastUsedStep)) {
                row->lastUsedStep = *step;
                right = true;
            }
        } else if (!confirming && typed.size() == kRecoveryCodeLength) {
            right = std::erase(row->recoveryCodeHashes, Aws::Sha256Hex(typed)) > 0;
        }

        row->lockedUntilUs.reset();
        if (!right) {
            answer.outcome = Outcome::Wrong;
            if (++row->failedChecks >= kWrongCodesBeforeLock) {
                row->failedChecks = 0;
                row->lockedUntilUs = nowUs +
                    std::chrono::duration_cast<std::chrono::microseconds>(kLockTime).count();
                answer.outcome = Outcome::Locked;
                answer.lockedUntilUs = row->lockedUntilUs;
            }
            codes.Save(transaction, *row);
            return;
        }
        row->failedChecks = 0;
        if (confirming) {
            row->confirmedUs = nowUs;
            answer.recoveryCodes = MakeRecoveryCodes(row->recoveryCodeHashes);
        }
        codes.Save(transaction, *row);
        answer.outcome = Outcome::Right;
        answer.openUntilUs = nowUs +
            std::chrono::duration_cast<std::chrono::microseconds>(openFor_).count();
        codes.OpenSession(
            transaction, Aws::Sha256Hex(sessionToken), personId, answer.openUntilUs);
    });
    return answer;
}

std::optional<std::vector<std::string>> OperatorCodeCheck::NewRecoveryCodes(int64_t personId) {
    std::optional<std::vector<std::string>> made;
    control_.transactionProvider->RunInTransaction([&](Transaction& transaction) {
        made.reset();
        TableHelpers::OperatorCodes codes;
        auto row = codes.LookupForUpdate(transaction, personId);
        if (!row || !row->confirmedUs) return;
        made = MakeRecoveryCodes(row->recoveryCodeHashes);
        codes.Save(transaction, *row);
    });
    return made;
}

bool OperatorCodeCheck::IsOpen(int64_t personId, std::string_view sessionToken) const {
    if (sessionToken.empty()) return false;
    bool open = false;
    control_.transactionProvider->RunInTransaction([&](Transaction& transaction) {
        open = TableHelpers::OperatorCodes().SessionOpenUntil(
            transaction, Aws::Sha256Hex(sessionToken), personId).has_value();
    });
    return open;
}

bool OperatorCodeCheck::Reset(int64_t personId) {
    bool had = false;
    control_.transactionProvider->RunInTransaction([&](Transaction& transaction) {
        had = TableHelpers::OperatorCodes().Delete(transaction, personId);
    });
    return had;
}

ResetOperatorCodeResult RunResetOperatorCode(
    Tenancy::ControlAccess control, TransactionProviderPtr platformSite,
    DatabaseHelper platformSiteDatabase, std::string_view email) {
    std::optional<int64_t> personId;
    platformSite->RunInTransaction([&](Transaction& transaction) {
        const KeyValueTable person =
            TableHelpers::People(platformSiteDatabase).LookupPersonByEmail(transaction, email);
        personId = person.empty() ? std::nullopt : std::optional<int64_t>(
            std::stoll(person.at(std::string(DbSchema::kPeopleId))));
    });
    if (!personId) {
        return {false, "Nobody on the platform's site has that email address."};
    }
    if (!OperatorCodeCheck(std::move(control)).Reset(*personId)) {
        return {false, "They have no authenticator code to reset."};
    }
    return {true, "Done. They set up an authenticator again the next time they open the console."};
}

}  // namespace Console
