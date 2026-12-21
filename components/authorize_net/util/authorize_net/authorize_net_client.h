#pragma once

#include <string>
#include <string_view>

#include "util/http/http_client.h"
#include "util/payments/processor_client.h"

namespace AuthorizeNet {

// Phase 26.2 (VAMP parity G19): the production Authorize.Net client.
//
// JSON over HttpClient to the one request.api address. The studio's API login
// ID and transaction key go in every request body (Authorize.Net has no
// bearer token), and Authorize.Net answers HTTP 200 whatever happened: the
// answer says whether it worked in `messages.resultCode`, and a charge in
// `transactionResponse.responseCode`.
//
// What each ProcessorClient call means for Authorize.Net:
//
//  - A CARD IS NEVER TYPED INTO OUR PAGE. The browser's hosted card form
//    (AcceptUI) hands back a one-time payment nonce: `dataDescriptor` and
//    `dataValue`. The `sourceId` this client takes is that `dataValue`.
//
//  - CHECKOUT: CreatePayment with the nonce as `sourceId` and no customerId is
//    an authCaptureTransaction.
//
//  - SAVING A CARD: BeginCardSave has nothing to give the browser (the form
//    needs no server step), so it answers empty. CreateCard makes a payment
//    profile under the customer profile from the nonce, with Authorize.Net
//    checking the card (liveMode), then reads the card back for its brand,
//    last four and expiry. The card's id is `<customer profile id>:<payment
//    profile id>`: DisableCard has only the card's id, and Authorize.Net
//    needs both halves to delete one.
//
//  - CHARGING A SAVED CARD (a renewal): CreatePayment with the card's id as
//    `sourceId` and a non-empty `customerId` charges the payment profile.
//
//  - THE CUSTOMER is a customer profile (CIM). CreateCustomer makes one with an
//    id and description that are unique to the idempotency key, so asking again
//    with the key answers the profile it made. The email is not sent: a profile
//    is found by its key, and two people who share an address stay two.
//
//  - REFUNDS: RefundPayment takes the transaction id. A transaction that hasn't
//    settled (the day's batch isn't closed) is VOIDED, which takes back the
//    whole of it; one that has settled is REFUNDED, which can be any part of
//    it. Part of an unsettled payment can't be refunded until it settles, and
//    that is an InvalidRequestException saying so.
//
// Authorize.Net has no idempotency key. A payment or refund is therefore sent
// ONCE, whatever the RetryPolicy says: a request that was lost on the way back
// may have gone through, and sending it again could charge twice. Reads, and
// the profile calls (which answer "duplicate" with the id the first one made),
// do retry.
//
// A declined card, and a card the processor refuses for what is wrong with it
// (expired, invalid number), is a Payments::PaymentDeclinedException, the same
// as Square, Stripe and PayPal.
//
// The sandbox (apitest.authorize.net) takes sandbox keys; live takes live ones.
// A sandbox charge with the ZIP code 46282 is declined, the trigger the
// walkthrough uses for a declined renewal.
Payments::ProcessorClientPtr MakeAuthorizeNetClient(
    Http::HttpClientPtr httpClient,
    std::string apiLoginId,
    std::string transactionKey,
    Payments::Mode mode);

// The address every request goes to.
std::string_view AuthorizeNetUrl(Payments::Mode mode);

// A saved card's id is the two ids joined by this.
inline constexpr char kCardIdSeparator = ':';

}  // namespace AuthorizeNet
