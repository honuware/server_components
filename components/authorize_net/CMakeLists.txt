# Phase 26.2 (VAMP parity G19): honuware_authorize_net is the Authorize.Net JSON
# client (Accept.js tokens, customer and payment profiles for saved cards, void
# or refund by settlement state), a ProcessorClient implementation, plus the
# webhook signature check (HMAC-SHA512). It links payments + foundation (and
# libsodium for the HMAC and the merchant customer id), takes its keys at
# construction, and knows nothing of secrets or the database. Its include root
# is THIS directory, so `#include "util/authorize_net/authorize_net_client.h"`
# resolves here.
target_include_directories(honuware_authorize_net PUBLIC ${CMAKE_CURRENT_LIST_DIR})
add_subdirectory(util/authorize_net)
