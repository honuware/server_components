# Phase 26.1 (VAMP parity G19): honuware_paypal is the PayPal REST client (OAuth
# access token, Card Fields orders, the vault for saved cards, refunds, and the
# webhook verification call), a ProcessorClient implementation. It links
# payments + foundation (and libsodium for the base64 of its Basic header and
# the id it makes for a customer), takes its keys at construction, and knows
# nothing of secrets or the database. Its include root is THIS directory, so
# `#include "util/paypal/paypal_client.h"` resolves here.
target_include_directories(honuware_paypal PUBLIC ${CMAKE_CURRENT_LIST_DIR})
add_subdirectory(util/paypal)
