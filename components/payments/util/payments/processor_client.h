#pragma once

#include <chrono>
#include <cstdint>
#include <exception>
#include <memory>
#include <string>
#include <vector>

#include "processor_kind.h"

// Phase 13.1 (VAMP parity G19): the one interface every payment processor
// implements. Square's client is wrapped in it (honuware_square) and Stripe's
// implements it directly (honuware_stripe), so the app's payment logic asks a
// ProcessorClient and never learns which processor answered.
//
// The shapes follow Square's, because that is what the app already speaks:
//   - amounts are integer cents; currency is an ISO 4217 code, upper case;
//   - a payment's status is one of COMPLETED, APPROVED, PENDING, FAILED,
//     CANCELED (Stripe's own words are mapped onto these);
//   - "source" is whatever the browser's card form hands back: Square's nonce
//     or saved card id, Stripe's PaymentMethod id.
namespace Payments {

// ---- Errors ---------------------------------------------------------------
// The same few failures whichever processor raised them, so a caller catches
// one set. A declined card is a PaymentDeclinedException from Square and from
// Stripe alike, and the app answers both the same way.

class ProcessorException : public std::exception {
public:
    ProcessorException(std::string category, std::string code, std::string detail)
        : category_(std::move(category))
        , code_(std::move(code))
        , detail_(std::move(detail)) {}

    const char* what() const noexcept override { return detail_.c_str(); }
    const std::string& GetCategory() const { return category_; }
    const std::string& GetCode() const { return code_; }
    const std::string& GetDetail() const { return detail_; }

private:
    std::string category_;
    std::string code_;
    std::string detail_;
};

// The card was declined (issuer, funds, security code, a card that needs the
// customer present).
class PaymentDeclinedException : public ProcessorException {
public:
    PaymentDeclinedException(std::string code, std::string detail)
        : ProcessorException("PAYMENT_DECLINED", std::move(code), std::move(detail)) {}
};

// The request was malformed or named something that doesn't exist.
class InvalidRequestException : public ProcessorException {
public:
    InvalidRequestException(std::string code, std::string detail, std::string field = "")
        : ProcessorException("INVALID_REQUEST", std::move(code), std::move(detail))
        , field_(std::move(field)) {}

    const std::string& GetField() const { return field_; }

private:
    std::string field_;
};

// The studio's keys were refused (wrong, expired, revoked, or missing a
// permission a restricted key needs).
class AuthenticationException : public ProcessorException {
public:
    AuthenticationException(std::string code, std::string detail)
        : ProcessorException("AUTHENTICATION", std::move(code), std::move(detail)) {}
};

// Too many requests; retried with backoff before this reaches the caller.
class RateLimitException : public ProcessorException {
public:
    explicit RateLimitException(std::string detail)
        : ProcessorException("RATE_LIMIT", "RATE_LIMITED", std::move(detail)) {}
};

// The processor itself failed (5xx); retried before this reaches the caller.
class ServerException : public ProcessorException {
public:
    ServerException(std::string code, std::string detail)
        : ProcessorException("SERVER_ERROR", std::move(code), std::move(detail)) {}
};

// The processor could not be reached; retried before this reaches the caller.
class NetworkException : public std::exception {
public:
    explicit NetworkException(std::string message) : message_(std::move(message)) {}
    const char* what() const noexcept override { return message_.c_str(); }

private:
    std::string message_;
};

// How a caller should treat a failure, whichever processor it came from.
enum class ErrorKind {
    Declined,       // tell the customer; a different card may work
    InvalidRequest, // our request was wrong
    Authentication, // the studio's keys are refused
    Unavailable,    // rate limited, down or unreachable; try again later
    Unknown,        // not a processor error at all
};

ErrorKind ClassifyError(const std::exception& error);

// ---- Results --------------------------------------------------------------

struct PaymentResult {
    std::string paymentId;
    // COMPLETED, APPROVED, PENDING, CANCELED or FAILED; or REQUIRES_ACTION,
    // from an on-session Stripe payment whose card needs the customer to
    // confirm with their bank. That one is not paid: the caller gives
    // clientSecret to the browser and waits for the processor to confirm.
    std::string status;
    int64_t amountCents = 0;
    std::string currency;
    std::string rawJson;
    // Set with REQUIRES_ACTION. Last, so the brace initialisers that fill the
    // other five in order still compile.
    std::string clientSecret;
};

struct RefundResult {
    std::string refundId;
    std::string status;
    int64_t amountCents = 0;
    std::string currency;
    std::string rawJson;
};

struct CustomerResult {
    std::string customerId;
    std::string rawJson;
};

struct CardResult {
    std::string cardId;
    std::string brand;
    std::string last4;
    int64_t expMonth = 0;
    int64_t expYear = 0;
    std::string rawJson;
};

struct CardInfo {
    std::string cardId;
    std::string brand;
    std::string last4;
    int64_t expMonth = 0;
    int64_t expYear = 0;
    bool enabled = false;
};

// What the browser needs to start saving a card. Square's card form needs
// nothing from the server (empty); Stripe's SetupIntent gives the client
// secret the Payment Element confirms, and the id to hand back to CreateCard.
struct CardSetup {
    std::string setupId;
    std::string clientSecret;
};

// What "Test connection" learned from one harmless call.
struct PermissionCheck {
    std::string name;   // "Customers: read"
    bool granted = false;
};

struct ConnectionResult {
    bool ok = false;
    std::string accountName;  // the studio's name at the processor, if it says
    // Only a processor with restricted keys fills this (Stripe).
    std::vector<PermissionCheck> permissions;
    // The provider's own words when it refused (shown to the admin as is).
    std::string error;
};

struct RetryPolicy {
    int maxRetries = 3;
    std::chrono::milliseconds initialDelay{500};
    std::chrono::milliseconds maxDelay{30000};
    double backoffMultiplier = 2.0;
    bool addJitter = true;

    static RetryPolicy Default() { return {}; }
    static RetryPolicy NoRetry() { return {0, {}, {}, 1.0, false}; }
};

// The time to wait before retry number `attempt` (0 for the first retry):
// exponential, capped at maxDelay, with up to 10% jitter when enabled. Shared
// by both processors' clients.
std::chrono::milliseconds BackoffDelay(int attempt, const RetryPolicy& policy);

// The last attempt of a retried request that nobody answered: a lost connection,
// a 5xx or an answer that can't be read, so what it asked for may have been
// done. Only a success or a decline on a later attempt settles that. Any other
// refusal (too many calls, say) is about the later attempt alone, so the caller
// must hear of the unanswered one.
class UnansweredAttempt {
public:
    // `changesSomething`: whether the request can change anything at the
    // processor. A lookup can't, so nothing is remembered for one.
    explicit UnansweredAttempt(bool changesSomething) : changesSomething_(changesSomething) {}

    bool ChangesSomething() const { return changesSomething_; }

    // Both are called only from a catch block. Remember keeps the exception
    // being handled as the unanswered attempt's; Throw ends the request with the
    // unanswered attempt's exception, or the one being handled if there is none.
    void Remember();
    [[noreturn]] void Throw() const;

private:
    bool changesSomething_;
    std::exception_ptr attempt_;
};

// ---- The interface --------------------------------------------------------

class ProcessorClient {
public:
    virtual ~ProcessorClient() = default;

    virtual Processor GetProcessor() const = 0;

    // Charges `sourceId`. `customerId` is required to charge a saved card on
    // Stripe and optional on Square. `offSession` says the customer isn't
    // there (a renewal): Stripe then asks the card network for an exemption
    // from the customer's own authentication. On-session, a card that needs
    // that authentication comes back as REQUIRES_ACTION with a clientSecret.
    // Throws PaymentDeclinedException when the card is declined.
    // ServerException and NetworkException mean nobody answered, or not so that
    // it could be read, so the charge may have gone through. Square, Stripe and
    // PayPal throw them for that even when a later retry was refused for another
    // reason (rate limited, say).
    virtual PaymentResult CreatePayment(
        const std::string& sourceId,
        int64_t amountCents,
        const std::string& currency,
        const std::string& idempotencyKey,
        const std::string& note = "",
        const std::string& customerId = "",
        const RetryPolicy& retryPolicy = RetryPolicy::Default(),
        bool offSession = false) = 0;

    virtual CustomerResult CreateCustomer(
        const std::string& idempotencyKey,
        const std::string& email,
        const std::string& firstName,
        const std::string& lastName) = 0;

    virtual CustomerResult GetCustomer(const std::string& customerId) = 0;

    // Step one of saving a card: what the browser's form needs.
    virtual CardSetup BeginCardSave(
        const std::string& idempotencyKey,
        const std::string& customerId) = 0;

    // Step two: `sourceId` is the card nonce (Square) or the SetupIntent id /
    // PaymentMethod id the form confirmed (Stripe).
    virtual CardResult CreateCard(
        const std::string& idempotencyKey,
        const std::string& sourceId,
        const std::string& customerId) = 0;

    virtual std::vector<CardInfo> ListCards(const std::string& customerId) = 0;

    virtual void DisableCard(const std::string& cardId) = 0;

    virtual RefundResult RefundPayment(
        const std::string& paymentId,
        int64_t amountCents,
        const std::string& currency,
        const std::string& idempotencyKey,
        const std::string& reason = "",
        const RetryPolicy& retryPolicy = RetryPolicy::Default()) = 0;

    // One harmless call with these keys (Square: list locations; Stripe: read
    // the account). Never throws for a refusal: the provider's own error comes
    // back in `error`, so the Payments page can show it.
    virtual ConnectionResult TestConnection() = 0;

protected:
    ProcessorClient() = default;
    ProcessorClient(const ProcessorClient&) = default;
    ProcessorClient& operator=(const ProcessorClient&) = default;
};

using ProcessorClientPtr = std::shared_ptr<ProcessorClient>;

}  // namespace Payments
