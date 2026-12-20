#pragma once

#include <string>

#include "square_client.h"
#include "util/payments/processor_client.h"

namespace Square {

// Phase 13.1 (VAMP parity G19): Square as one implementation of
// Payments::ProcessorClient. A thin adapter over a SquareClient, so Square's own
// client (and every test written against it) is untouched: the adapter only
// renames types and turns Square's exceptions into the processor-neutral ones
// (a declined card is a Payments::PaymentDeclinedException, as it is on Stripe).
//
// `expectedLocationId`, when not empty, is the studio's configured Square
// location: Test connection then also checks the account has it, so a token
// from another account is caught before a switch rather than at a checkout.
Payments::ProcessorClientPtr MakeSquareProcessorClient(
    SquareClientPtr squareClient,
    std::string expectedLocationId = "");

}  // namespace Square
