#pragma once

#include <memory>
#include <string_view>

#include "util/http/http_client.h"

namespace Auth {

// Says whether a password is known from a data leak somewhere else.
class LeakedPasswordChecker {
public:
    virtual ~LeakedPasswordChecker() = default;

    // Never throws. False when it couldn't find out: a service that is down
    // must not stop anyone from choosing a password.
    //
    // May wait on the network, so call it with no database transaction open.
    virtual bool IsLeaked(std::string_view password) = 0;

protected:
    LeakedPasswordChecker() = default;
    LeakedPasswordChecker(const LeakedPasswordChecker&) = default;
    LeakedPasswordChecker& operator=(const LeakedPasswordChecker&) = default;
};

using LeakedPasswordCheckerPtr = std::shared_ptr<LeakedPasswordChecker>;

// Asks Pwned Passwords (https://haveibeenpwned.com/API/v3#PwnedPasswords).
// Only the first five characters of the password's SHA-1 are sent. The answer is
// every leaked hash that starts with them, and the rest is compared here, so the
// service never learns the password, its hash, or whether it was found.
class PwnedPasswordsChecker : public LeakedPasswordChecker {
public:
    // The longest anyone setting a password waits for the answer.
    static constexpr long kTimeoutMilliseconds = 2000;

    explicit PwnedPasswordsChecker(Http::HttpClientPtr httpClient);

    bool IsLeaked(std::string_view password) override;

private:
    Http::HttpClientPtr httpClient_;
};

}  // namespace Auth
