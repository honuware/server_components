# Phase 13.2 (VAMP parity G19): honuware_stripe is the Stripe REST client (form
# encoded requests over HttpClient, SetupIntents to save cards, off-session
# PaymentIntents for renewals), a ProcessorClient implementation, plus the
# webhook signature check. It links payments + foundation (and libsodium for the
# webhook's HMAC), takes its key at construction, and knows nothing of secrets
# or the database. Its include root is THIS directory, so
# `#include "util/stripe/stripe_client.h"` resolves here.
target_include_directories(honuware_stripe PUBLIC ${CMAKE_CURRENT_LIST_DIR})
add_subdirectory(util/stripe)
