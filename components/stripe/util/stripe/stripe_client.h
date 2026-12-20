#pragma once

#include <string>

#include "util/http/http_client.h"
#include "util/payments/processor_client.h"

namespace Stripe {

// Phase 13.2 (VAMP parity G19): the production Stripe client.
//
// REST over HttpClient with form-encoded requests and timeouts. Cards are saved
// with SetupIntents: BeginCardSave creates one and hands the browser its client
// secret, the browser's Payment Element confirms it, and CreateCard takes the
// SetupIntent id back, checks it succeeded, and reads the card it saved.
// Renewals are off-session PaymentIntents on a saved PaymentMethod.
//
// Stripe's words are mapped onto the processor-neutral ones the app speaks:
//   PaymentIntent succeeded         -> COMPLETED
//   PaymentIntent requires_capture  -> APPROVED
//   PaymentIntent processing        -> PENDING
//   PaymentIntent canceled          -> CANCELED
// and a card_error is a Payments::PaymentDeclinedException, the same as a
// declined Square charge. A PaymentIntent that comes back needing the
// customer's own authentication (requires_action) is a decline too: nobody is
// there to give it.
//
// `secretKey` is the studio's secret (sk_) or restricted (rk_) key. Requests
// carry a pinned Stripe-Version so Stripe's own changes don't change what we
// parse, and an Idempotency-Key on every POST so a retry never charges twice.
Payments::ProcessorClientPtr MakeStripeClient(
    Http::HttpClientPtr httpClient,
    std::string secretKey);

// The API version every request pins.
std::string_view StripeApiVersion();

}  // namespace Stripe
