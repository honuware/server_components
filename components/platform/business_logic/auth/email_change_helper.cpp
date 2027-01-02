#include "email_change_helper.h"

#include <cstddef>
#include <stdexcept>
#include <string>

#include "business_logic/auth/auth_helper.h"
#include "business_logic/auth/email_change_mail.h"
#include "business_logic/auth/login_gate.h"
#include "business_logic/auth/person.h"
#include "db_schema/email_verifications.h"
#include "db_schema/login_attempts.h"
#include "db_schema/people.h"
#include "sql_util/table_helpers/login_attempts.h"
#include "util/logging.h"
#include "util/mail/tenant_branding.h"
#include "util/secrets/secret_keys.h"
#include "util/thread_pool.h"

namespace Auth {

namespace {

// 32 random bytes: 43 characters of base64 in the link.
constexpr size_t kSecretBytes = 32;
constexpr int64_t kHourUs = 60LL * 60LL * 1000000LL;
// Used when the secrets row is missing: an upgraded database has no row until
// someone adds one.
constexpr std::string_view kDefaultConfirmPath = "confirm-email-change";
constexpr size_t kMaxAddressLength = 254;
constexpr size_t kMaxLocalPartLength = 64;
constexpr std::string_view kLocalPartPunctuation = ".!#$%*+/=?^_`{|}~'-";

std::string ReadColumn(const KeyValueTable& row, std::string_view column) {
    auto it = row.find(std::string(column));
    return (it == row.end()) ? std::string() : it->second;
}

bool IsAsciiAlphanumeric(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

std::string LookupConfirmPath(
    Transaction& transaction, const Secrets::SecretsHelperPtr& secrets) {
    try {
        std::string path = secrets->LookupSecret(
            transaction, Secrets::kWebsiteEmailChangeLink);
        if (!path.empty()) {
            return path;
        }
    } catch (...) {
    }
    return std::string(kDefaultConfirmPath);
}

// The confirmation link, to the new address.
::Mail::MailMessage MakeConfirmMail(
    Transaction& transaction,
    const Secrets::SecretsHelperPtr& secrets,
    const ::Mail::TenantBranding& branding,
    const KeyValueTable& person,
    const std::string& newEmail,
    const std::string& secret) {
    Mail::EmailChangeMailData data;
    data.firstName = ReadColumn(person, DbSchema::kPeopleFirstName);
    data.currentEmail = ReadColumn(person, DbSchema::kPeopleEmail);
    data.newEmail = newEmail;
    data.secret = secret;
    data.confirmPath = LookupConfirmPath(transaction, secrets);
    data.ttlHours = EmailChangeHelper::kLinkTtlHours;

    ::Mail::MailMessage message(
        ::Mail::LoadSenderAddress(*secrets, transaction),
        ::Mail::MailAddress{
            data.firstName + " " + ReadColumn(person, DbSchema::kPeopleLastName),
            newEmail });
    message.SetSubject(Mail::GenerateEmailChangeConfirmMailSubject(branding));
    message.SetBodyHtml(Mail::GenerateEmailChangeConfirmMailBody(data, branding));
    return message;
}

// The note to the owner of an address that has an account. No name with the
// address: see email_change_mail.h.
::Mail::MailMessage MakeAddressTakenMail(
    const ::Mail::MailAddress& sender,
    const ::Mail::TenantBranding& branding,
    const std::string& ownerEmail) {
    ::Mail::MailMessage message(sender, ::Mail::MailAddress{ "", ownerEmail });
    message.SetSubject(Mail::GenerateEmailChangeAddressTakenMailSubject(branding));
    message.SetBodyHtml(Mail::GenerateEmailChangeAddressTakenMailBody(branding));
    return message;
}

// Sends on the ThreadPool: the SMTP round trip stays out of the response, and
// the task never touches the database.
void QueueMail(::Mail::MailHelperPtr mail, ::Mail::MailMessage message) {
    if (!mail) {
        return;
    }
    ThreadPool::GetInstance().Queue([mail, message]() {
        try {
            mail->SendMail(message);
        } catch (const std::exception& e) {
            LogError() << "[email_change] event=mail_failed error=\""
                       << e.what() << "\"\n";
        } catch (...) {
            LogError() << "[email_change] event=mail_failed error=unknown\n";
        }
    });
}

}  // namespace

EmailChangeHelper::EmailChangeHelper(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper),
      people_(databaseHelper),
      pendingChanges_(databaseHelper, nullptr) {
}

std::string EmailChangeHelper::HashLink(
    std::string_view secret, std::string_view newEmail) {
    try {
        AuthHelper auth;
        Blob bytes = auth.Base64Decode(std::string(secret));
        if (bytes.empty()) {
            return {};
        }
        bytes.push_back(std::byte{ 0 });
        for (char c : TableHelpers::NormalizePersonEmail(newEmail)) {
            bytes.push_back(static_cast<std::byte>(c));
        }
        return auth.HashBinary(bytes);
    } catch (...) {
        return {};
    }
}

bool EmailChangeHelper::IsUsableAddress(std::string_view email) {
    if (TableHelpers::IsReservedEmailAddress(email)) {
        return false;
    }
    if (email.size() < 3 || email.size() > kMaxAddressLength) {
        return false;
    }
    const size_t at = email.find('@');
    if (at == std::string_view::npos || at == 0 ||
        email.find('@', at + 1) != std::string_view::npos) {
        return false;
    }
    const std::string_view local = email.substr(0, at);
    const std::string_view domain = email.substr(at + 1);
    if (local.size() > kMaxLocalPartLength) {
        return false;
    }
    for (char c : local) {
        if (!IsAsciiAlphanumeric(c) &&
            kLocalPartPunctuation.find(c) == std::string_view::npos) {
            return false;
        }
    }
    if (domain.empty() || domain.find('.') == std::string_view::npos ||
        domain.front() == '.' || domain.back() == '.' ||
        domain.front() == '-' || domain.find("..") != std::string_view::npos) {
        return false;
    }
    for (char c : domain) {
        if (!IsAsciiAlphanumeric(c) && c != '.' && c != '-') {
            return false;
        }
    }
    return true;
}

EmailChangeRequestOutcome EmailChangeHelper::RequestChange(
    Transaction& transaction,
    Secrets::SecretsHelperPtr secrets,
    ::Mail::MailHelperPtr mail,
    int64_t personId,
    std::string_view currentPassword,
    std::string_view newEmail,
    std::string_view clientIp) {
    if (!secrets) {
        throw std::invalid_argument(
            "EmailChangeHelper::RequestChange - secrets is null");
    }
    KeyValueTable person = people_.GetPersonById(transaction, personId);
    if (person.empty() || ReadColumn(person, DbSchema::kPeopleEmailVerifiedAt).empty()) {
        throw std::invalid_argument(
            "EmailChangeHelper::RequestChange - not a verified account");
    }
    const std::string currentEmail = ReadColumn(person, DbSchema::kPeopleEmail);
    const std::string wanted = TableHelpers::NormalizePersonEmail(newEmail);
    if (wanted == TableHelpers::NormalizePersonEmail(currentEmail)) {
        return EmailChangeRequestOutcome::Unchanged;
    }
    if (!IsUsableAddress(wanted)) {
        return EmailChangeRequestOutcome::InvalidAddress;
    }

    if (ReadColumn(person, DbSchema::kPeoplePasswordHash).empty()) {
        return EmailChangeRequestOutcome::NoPassword;
    }
    if (currentPassword.empty()) {
        return EmailChangeRequestOutcome::WrongPassword;
    }
    // Whoever holds an open session could otherwise guess the password here
    // without end.
    switch (PersonHelper(databaseHelper_).CheckCurrentPassword(
        transaction, secrets, personId, currentPassword, clientIp)) {
    case PersonHelper::CurrentPasswordResult::Right:
        break;
    case PersonHelper::CurrentPasswordResult::Wrong:
        return EmailChangeRequestOutcome::WrongPassword;
    case PersonHelper::CurrentPasswordResult::TooManyAttempts:
        return EmailChangeRequestOutcome::TooManyPasswordAttempts;
    }
    LoginGate gate(databaseHelper_);
    if (gate.CheckBeforeEmailChangeMail(transaction, secrets, wanted, personId) !=
        LoginGateResult::Allow) {
        return EmailChangeRequestOutcome::TooManyMails;
    }
    TableHelpers::LoginAttempts attempts(databaseHelper_);
    for (const std::string& counted :
         { wanted, LoginGate::AccountKey(personId) }) {
        attempts.RecordAttempt(transaction, counted, clientIp,
            DbSchema::kLoginAttemptsKindEmailChange, /*success=*/true);
    }

    AuthHelper auth;
    const Blob secretBytes = auth.RandomBytes(kSecretBytes);
    const std::string secret = auth.Base64Encode(secretBytes);
    const int64_t nowUs = std::stoll(
        transaction.RunSqlStatementReturningOneValue("SELECT now_us()"));
    pendingChanges_.ReplaceForPerson(
        transaction, personId, wanted, HashLink(secret, wanted),
        nowUs + kLinkTtlHours * kHourUs);

    // Only now is the address looked up, and nothing but the mail depends on
    // the answer. The confirmation is written either way, so whatever fails or
    // takes time does so for both kinds of address.
    const ::Mail::TenantBranding branding =
        ::Mail::LoadTenantBranding(*secrets, transaction);
    const ::Mail::MailMessage confirmation = MakeConfirmMail(
        transaction, secrets, branding, person, wanted, secret);
    const KeyValueTable owner = people_.LookupPersonByEmail(transaction, wanted);
    if (owner.empty()) {
        QueueMail(mail, confirmation);
    } else {
        // `secret` goes no further, so nobody can confirm the row above, even
        // if the address is free again by then.
        QueueMail(mail, MakeAddressTakenMail(
            confirmation.GetFrom(), branding, ReadColumn(owner, DbSchema::kPeopleEmail)));
    }
    return EmailChangeRequestOutcome::Mailed;
}

std::string EmailChangeHelper::GetPendingEmail(
    Transaction& transaction, int64_t personId) {
    return pendingChanges_.GetPendingNewEmail(transaction, personId);
}

EmailChangeConfirmResult EmailChangeHelper::ConfirmChange(
    Transaction& transaction,
    Secrets::SecretsHelperPtr secrets,
    ::Mail::MailHelperPtr mail,
    std::string_view email,
    std::string_view newEmail,
    std::string_view secret) {
    if (!secrets) {
        throw std::invalid_argument(
            "EmailChangeHelper::ConfirmChange - secrets is null");
    }
    EmailChangeConfirmResult result;
    KeyValueTable person = people_.LookupPersonByEmail(transaction, email);
    if (person.empty() || ReadColumn(person, DbSchema::kPeopleEmailVerifiedAt).empty()) {
        return result;
    }
    const int64_t personId = std::stoll(ReadColumn(person, DbSchema::kPeopleId));
    const std::string wanted = TableHelpers::NormalizePersonEmail(newEmail);
    if (!IsUsableAddress(wanted)) {
        return result;
    }

    // A wrong link touches nothing. Anyone can post here knowing only the
    // member's address, so a count of wrong tries (with a cap that deleted
    // the row) let a stranger spend the member's link. The secret is 32
    // random bytes: it can't be guessed, so there is nothing to count.
    const std::string presentedHash = HashLink(secret, wanted);
    KeyValueTable link = pendingChanges_.LockLiveForPerson(transaction, personId);
    if (link.empty() || presentedHash.empty() ||
        !AuthHelper::ConstantTimeEqual(
            ReadColumn(link, DbSchema::kEmailVerificationsTokenHash),
            presentedHash)) {
        return result;
    }

    pendingChanges_.DeleteForPerson(transaction, personId);
    if (!people_.LookupPersonByEmail(transaction, wanted).empty()) {
        result.outcome = EmailChangeConfirmOutcome::AddressTaken;
        return result;
    }

    const std::string oldEmail = ReadColumn(person, DbSchema::kPeopleEmail);
    // Following the link proved the new inbox, so the account stays verified.
    people_.UpdatePerson(
        transaction, personId, { { std::string(DbSchema::kPeopleEmail), wanted } });

    const std::string firstName = ReadColumn(person, DbSchema::kPeopleFirstName);
    const ::Mail::TenantBranding branding =
        ::Mail::LoadTenantBranding(*secrets, transaction);
    ::Mail::MailMessage notice(
        ::Mail::LoadSenderAddress(*secrets, transaction),
        ::Mail::MailAddress{
            firstName + " " + ReadColumn(person, DbSchema::kPeopleLastName),
            oldEmail });
    notice.SetSubject(Mail::GenerateEmailChangedNoticeSubject(branding));
    notice.SetBodyHtml(Mail::GenerateEmailChangedNoticeBody(
        firstName, oldEmail, wanted, branding));
    QueueMail(mail, notice);

    result.outcome = EmailChangeConfirmOutcome::Changed;
    result.personId = personId;
    result.oldEmail = oldEmail;
    result.newEmail = wanted;
    return result;
}

}  // namespace Auth
