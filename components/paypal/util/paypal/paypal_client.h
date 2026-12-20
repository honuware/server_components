#pragma once

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "util/http/http_client.h"
#include "util/payments/processor_client.h"

namespace PayPal {

// Phase 26.1 (VAMP parity G19): the production PayPal client.
//
// REST over HttpClient, JSON in and out. The studio's client ID and secret buy
// an access token (cached until a minute before it runs out, and dropped if
// PayPal refuses it); every call after that carries it.
//
// How a card is taken, and what each ProcessorClient call means for PayPal:
//
//  - CHECKOUT (a card typed into PayPal's Card Fields). The browser's
//    `createOrder` asks our server to make an order: PayPalExtras::CreateOrder.
//    Card Fields confirms it, and `onApprove` hands back the order id. The
//    server then calls CreatePayment with that order id as `sourceId` and NO
//    customerId. CreatePayment first reads the order and refuses it unless its
//    amount and currency are the ones the server asked to charge (a browser
//    can't talk the price down), then captures it. The payment id it answers
//    with is the CAPTURE id, which is what RefundPayment takes.
//
//  - SAVING A CARD. BeginCardSave makes a vault setup token, whose id is what
//    Card Fields' `createVaultSetupToken` hands back to the browser. Once the
//    card is attached, CreateCard turns that setup token into a payment token
//    (the saved card) and reads its brand, last four and expiry.
//
//  - CHARGING A SAVED CARD (a renewal, or checkout with a saved card): CreatePayment
//    with the payment token as `sourceId` and a non-empty `customerId`. The
//    order is made and captured in the one call, with the stored-credential
//    flags PayPal wants: merchant-initiated and recurring when `offSession`,
//    customer-initiated otherwise.
//
//  - THE CUSTOMER. PayPal has no call that makes a customer ahead of its first
//    saved card, so CreateCustomer is local: it returns a stable merchant
//    customer id (`mc_` plus a hash of the idempotency key) that BeginCardSave
//    sends as `merchant_customer_id`. PayPal's own customer id exists only once
//    a card is saved (it is in CreateCard's rawJson as `customer.id`), and
//    ListCards, which PayPal can only ask by that id, refuses a merchant id.
//
// PayPal's words are mapped onto the processor-neutral ones: a capture that
// COMPLETED is COMPLETED, one that is PENDING is PENDING, and a declined card
// (INSTRUMENT_DECLINED and its kin, or a capture PayPal marks DECLINED) is a
// Payments::PaymentDeclinedException, the same as Square and Stripe.
//
// Two things a card checkout and a webhook need that the processor-neutral
// interface has no call for are PayPal's own: PayPalExtras. The client
// MakePayPalClient makes is both, and AsPayPalExtras reaches the second half.
class PayPalExtras {
public:
    virtual ~PayPalExtras() = default;

    // An order the browser's Card Fields will confirm.
    struct OrderResult {
        std::string orderId;
        std::string status;  // PayPal's: CREATED
        std::string rawJson;
    };

    // The headers PayPal sends with a webhook, which it checks the event
    // against.
    struct WebhookHeaders {
        std::string transmissionId;    // PAYPAL-TRANSMISSION-ID
        std::string transmissionTime;  // PAYPAL-TRANSMISSION-TIME
        std::string transmissionSig;   // PAYPAL-TRANSMISSION-SIG
        std::string certUrl;           // PAYPAL-CERT-URL
        std::string authAlgo;          // PAYPAL-AUTH-ALGO
    };

    // Makes an order for `amountCents` that the browser's Card Fields confirms.
    // Its id goes back to the browser, and comes back to CreatePayment.
    virtual OrderResult CreateOrder(
        int64_t amountCents,
        const std::string& currency,
        const std::string& idempotencyKey,
        const std::string& note = "") = 0;

    // Has PayPal itself check that `rawBody` is an event it sent for the
    // webhook `webhookId`: PayPal's signature is checked against a certificate
    // PayPal publishes, so we send it the headers and the body and take its
    // word. `rawBody` is sent exactly as received. True only on SUCCESS. A
    // PayPal that can't be reached throws NetworkException.
    virtual bool VerifyWebhook(
        const WebhookHeaders& headers,
        std::string_view rawBody,
        const std::string& webhookId) = 0;

protected:
    PayPalExtras() = default;
    PayPalExtras(const PayPalExtras&) = default;
    PayPalExtras& operator=(const PayPalExtras&) = default;
};

using PayPalExtrasPtr = std::shared_ptr<PayPalExtras>;

// Reads the monotonic clock; a test supplies its own so a token's expiry can be
// crossed without waiting.
using Clock = std::function<std::chrono::steady_clock::time_point()>;

// `clientId` and `clientSecret` are the studio's REST app credentials for
// `mode`: sandbox keys talk to api-m.sandbox.paypal.com and live keys to
// api-m.paypal.com.
Payments::ProcessorClientPtr MakePayPalClient(
    Http::HttpClientPtr httpClient,
    std::string clientId,
    std::string clientSecret,
    Payments::Mode mode,
    Clock clock = {});

// The PayPal-only half of a client MakePayPalClient (or TestPayPalClient) made;
// null for any other processor's client.
PayPalExtrasPtr AsPayPalExtras(const Payments::ProcessorClientPtr& client);

// The API host a mode talks to.
std::string_view PayPalBaseUrl(Payments::Mode mode);

// A merchant customer id made by CreateCustomer starts with this.
inline constexpr std::string_view kMerchantCustomerPrefix = "mc_";

}  // namespace PayPal
