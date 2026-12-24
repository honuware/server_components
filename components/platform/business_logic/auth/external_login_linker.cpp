#include "business_logic/auth/external_login_linker.h"

#include <algorithm>
#include <cctype>

#include <sodium.h>

#include "business_logic/auth/auth_helper.h"
#include "business_logic/auth/id_token_verifier.h"
#include "business_logic/auth/login_gate.h"
#include "business_logic/auth/person.h"
#include "db_schema/external_login_codes.h"
#include "db_schema/people.h"
#include "db_schema/person_external_logins.h"
#include "util/types.h"

namespace Auth {

namespace {

constexpr size_t kMaxNameLength = 100;
constexpr size_t kBrowserBindingBytes = 32;
// Base64url of 32 bytes, without padding.
constexpr size_t kBrowserBindingLength = 43;

std::string Column(const KeyValueTable& row, std::string_view column) {
    auto found = row.find(std::string(column));
    return found == row.end() ? "" : found->second;
}

std::string Trimmed(std::string_view text) {
    size_t start = 0;
    size_t end = text.size();
    while (start < end && std::isspace(static_cast<unsigned char>(text[start]))) {
        ++start;
    }
    while (end > start && std::isspace(static_cast<unsigned char>(text[end - 1]))) {
        --end;
    }
    return std::string(text.substr(start, end - start));
}

bool NameIsUsable(const std::string& name) {
    return !name.empty() && name.size() <= kMaxNameLength;
}

// The code's hash, as the shared sign-in address stored it.
std::string HashCode(std::string_view code) {
    AuthHelper auth;
    Blob bytes(code.size());
    for (size_t i = 0; i < code.size(); ++i) {
        bytes[i] = static_cast<std::byte>(code[i]);
    }
    return auth.HashBinary(bytes);
}

}  // namespace

std::string NewBrowserBinding() {
    AuthHelper auth;
    Blob bytes = auth.RandomBytes(kBrowserBindingBytes);
    std::string raw(bytes.size(), '\0');
    for (size_t i = 0; i < bytes.size(); ++i) {
        raw[i] = static_cast<char>(bytes[i]);
    }
    return Base64UrlEncode(raw);
}

bool IsWellFormedBrowserBinding(std::string_view text) {
    if (text.size() != kBrowserBindingLength) {
        return false;
    }
    return std::all_of(text.begin(), text.end(), [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_';
    });
}

std::string HashBrowserBinding(std::string_view binding) {
    unsigned char digest[crypto_hash_sha256_BYTES];
    crypto_hash_sha256(
        digest, reinterpret_cast<const unsigned char*>(binding.data()), binding.size());
    return Base64UrlEncode(std::string_view(
        reinterpret_cast<const char*>(digest), sizeof(digest)));
}

std::string HashExternalLoginCode(std::string_view code, std::string_view browserBindingHash) {
    // A code is base64url, so the dot can't be part of it.
    std::string bound(code);
    bound += '.';
    bound += browserBindingHash;
    return HashCode(bound);
}

ExternalLoginLinker::ExternalLoginLinker(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper),
      people_(databaseHelper),
      logins_(databaseHelper),
      codes_(databaseHelper) {}

bool ExternalLoginLinker::HasPassword(
    Transaction& transaction, int64_t personId) const {
    KeyValueTable person = people_.GetPersonById(transaction, personId);
    return !person.empty() && !Column(person, DbSchema::kPeoplePasswordHash).empty();
}

RemoveLinkOutcome ExternalLoginLinker::RemoveLink(
    Transaction& transaction, int64_t personId, int64_t linkId) {
    KeyValueTableArray links = logins_.ListForPerson(transaction, personId);
    const std::string wanted = std::to_string(linkId);
    const bool owned = std::any_of(links.begin(), links.end(), [&](const KeyValueTable& link) {
        return Column(link, DbSchema::kPersonExternalLoginsId) == wanted;
    });
    if (!owned) {
        return RemoveLinkOutcome::NotFound;
    }
    if (links.size() <= 1 && !HasPassword(transaction, personId)) {
        return RemoveLinkOutcome::LastWayIn;
    }
    return logins_.RemoveForPerson(transaction, personId, linkId)
        ? RemoveLinkOutcome::Removed
        : RemoveLinkOutcome::NotFound;
}

ExternalSignInResult ExternalLoginLinker::Finish(
    Transaction& transaction,
    Secrets::SecretsHelperPtr secrets,
    ::Mail::MailHelperPtr mail,
    const ExternalSignInRequest& request,
    const ExternalSignInPersonGuard& guard) {
    ExternalSignInResult result;

    // From a browser that didn't start this sign-in there is no such code:
    // refused before any password is checked and before anything is linked.
    KeyValueTable code =
        request.code.empty() || !IsWellFormedBrowserBinding(request.browserBinding)
        ? KeyValueTable{}
        : codes_.FindLive(
              transaction,
              HashExternalLoginCode(request.code, HashBrowserBinding(request.browserBinding)),
              request.siteKey);
    if (code.empty()) {
        result.outcome = ExternalSignInOutcome::InvalidCode;
        return result;
    }
    const int64_t codeId = std::stoll(Column(code, DbSchema::kExternalLoginCodesId));
    const std::string provider = Column(code, DbSchema::kExternalLoginCodesProvider);
    const std::string subject = Column(code, DbSchema::kExternalLoginCodesSubject);
    // Lower-case, as people stores it.
    const std::string email = TableHelpers::NormalizePersonEmail(
        Column(code, DbSchema::kExternalLoginCodesEmail));
    // Only Google's word counts, and only when its token said so.
    const bool providerVouchedForEmail =
        provider == DbSchema::kExternalProviderGoogle &&
        Column(code, DbSchema::kExternalLoginCodesEmailVerified) == "t";
    result.provider = provider;
    result.email = email;

    auto mayJoin = [&](int64_t personId) {
        return !guard || guard(transaction, personId);
    };
    auto refuse = [&]() {
        // The code is spent: a refusal is not a thing to try again with.
        codes_.Consume(transaction, codeId);
        result.outcome = ExternalSignInOutcome::Refused;
        return result;
    };

    // Before any lookup: a claim of a person without a sign-in's placeholder
    // must not find them, and a claim of a future one must not take it.
    if (TableHelpers::IsReservedEmailAddress(email)) {
        return refuse();
    }

    // 1. A link we already have signs straight in.
    KeyValueTable link = logins_.FindBySubject(transaction, provider, subject);
    if (!link.empty()) {
        const int64_t personId = std::stoll(Column(link, DbSchema::kPersonExternalLoginsPersonId));
        const int64_t linkId = std::stoll(Column(link, DbSchema::kPersonExternalLoginsId));
        KeyValueTable person = people_.GetPersonById(transaction, personId);
        if (person.empty() ||
            TableHelpers::IsNoSignInEmail(Column(person, DbSchema::kPeopleEmail)) ||
            !mayJoin(personId)) {
            return refuse();
        }
        if (!codes_.Consume(transaction, codeId)) {
            result.outcome = ExternalSignInOutcome::InvalidCode;
            return result;
        }
        result.personId = personId;
        result.email = Column(person, DbSchema::kPeopleEmail);
        logins_.RecordUse(transaction, linkId, email);
        // An account made by a Microsoft sign-in whose address was never
        // verified can't start a session. Verifying it takes this link away
        // (PersonHelper::VerifyPersonEmail).
        result.outcome = Column(person, DbSchema::kPeopleEmailVerifiedAt).empty()
            ? ExternalSignInOutcome::VerifyEmail
            : ExternalSignInOutcome::SignedIn;
        return result;
    }

    // A new link needs an address to find the account by.
    if (email.empty() || email.find('@') == std::string::npos) {
        return refuse();
    }

    PersonHelper personHelper(databaseHelper_);
    KeyValueTable person = people_.LookupPersonByEmail(transaction, email);

    if (!person.empty()) {
        const int64_t personId = std::stoll(Column(person, DbSchema::kPeopleId));
        if (!mayJoin(personId)) {
            return refuse();
        }
        if (providerVouchedForEmail) {
            // Google says this address is the signer's own.
            if (!codes_.Consume(transaction, codeId)) {
                result.outcome = ExternalSignInOutcome::InvalidCode;
                return result;
            }
            if (Column(person, DbSchema::kPeopleEmailVerifiedAt).empty()) {
                // The account was made, unverified, by whoever typed this
                // address into the register form, and may not have been the
                // address's owner. Google has now shown the owner is here, so
                // the address is verified, and the password that was set
                // before is cleared (and every session ended) so that a
                // squatter who set it can't use it. Links made while the
                // account was unverified go too: a Microsoft tenant's admin
                // chooses the address it claims, so such a link is just as
                // much the squatter's way back in as the password.
                people_.UpdatePassword(transaction, personId, "");
                personHelper.LogoutPerson(transaction, personId);
                logins_.RemoveAllForPerson(transaction, personId);
                people_.VerifyPersonEmail(transaction, email);
            }
            logins_.AddLink(transaction, personId, provider, subject, email);
            result.personId = personId;
            result.email = Column(person, DbSchema::kPeopleEmail);
            result.linkedNow = true;
            result.outcome = ExternalSignInOutcome::SignedIn;
            return result;
        }

        // NOT vouched for (every Microsoft sign-in): the address matching is
        // not enough. The account's password, once.
        if (request.password.empty()) {
            result.outcome = ExternalSignInOutcome::PasswordRequired;
            return result;
        }
        // LoginPerson counts a failure but does not refuse a locked account
        // (the login endpoint does that through the gate), so the same gate
        // runs here: a locked or over-tried account is refused whatever
        // password arrives.
        LoginGate gate(databaseHelper_);
        if (gate.CheckBeforeLogin(transaction, secrets, email, "") != LoginGateResult::Allow) {
            result.outcome = ExternalSignInOutcome::Refused;
            return result;
        }
        PersonHelper::LoginAttemptResult attempt = personHelper.LoginPerson(
            transaction, secrets, email, request.password);
        if (!attempt.success) {
            // The code stays good, so a typo can be tried again. The sticky
            // lockout inside LoginPerson is what limits the guesses.
            result.outcome = ExternalSignInOutcome::Refused;
            return result;
        }
        if (!codes_.Consume(transaction, codeId)) {
            result.outcome = ExternalSignInOutcome::InvalidCode;
            return result;
        }
        logins_.AddLink(transaction, personId, provider, subject, email);
        result.personId = personId;
        result.email = Column(person, DbSchema::kPeopleEmail);
        result.linkedNow = true;
        result.outcome = ExternalSignInOutcome::SignedIn;
        return result;
    }

    // 2. No account has the address: a new one, after its name.
    const std::string firstName = Trimmed(request.firstName);
    const std::string lastName = Trimmed(request.lastName);
    if (!NameIsUsable(firstName) || !NameIsUsable(lastName)) {
        result.outcome = ExternalSignInOutcome::NameRequired;
        result.firstName = Column(code, DbSchema::kExternalLoginCodesFirstName);
        result.lastName = Column(code, DbSchema::kExternalLoginCodesLastName);
        return result;
    }
    if (!codes_.Consume(transaction, codeId)) {
        result.outcome = ExternalSignInOutcome::InvalidCode;
        return result;
    }
    result.newAccount = true;
    result.linkedNow = true;
    if (providerVouchedForEmail) {
        // Google vouched for the address: verified from the start.
        const int64_t personId = people_.AddPerson(transaction, email, firstName, lastName, "");
        people_.VerifyPersonEmail(transaction, email);
        logins_.AddLink(transaction, personId, provider, subject, email);
        result.personId = personId;
        result.outcome = ExternalSignInOutcome::SignedIn;
        return result;
    }
    // Microsoft's address gets the usual verification email. The account is
    // made the normal way, with a password nobody knows, and then given none.
    AuthHelper auth;
    const std::string unknownPassword = auth.Base64Encode(auth.RandomBytes(32));
    personHelper.PreliminaryRegisterPerson(
        transaction, secrets, mail,
        PersonInfo{ email, firstName, lastName }, unknownPassword,
        /*sendEmail=*/mail != nullptr);
    KeyValueTable created = people_.LookupPersonByEmail(transaction, email);
    const int64_t personId = std::stoll(Column(created, DbSchema::kPeopleId));
    people_.UpdatePassword(transaction, personId, "");
    logins_.AddLink(transaction, personId, provider, subject, email);
    result.personId = personId;
    result.outcome = ExternalSignInOutcome::VerifyEmail;
    return result;
}

}  // namespace Auth
