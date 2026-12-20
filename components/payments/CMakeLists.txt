# Phase 13 (VAMP parity, G19): honuware_payments is the processor-neutral side
# of taking payments — the ProcessorClient interface Square and Stripe both
# implement, the processor/mode names, and the pure settings types (public
# config, masked keys, CSP sources). It links foundation ONLY, like square: no
# secrets, no database. The settings STORE (config_secrets) is platform's;
# each processor's client lives in its own component (square, stripe).
target_include_directories(honuware_payments PUBLIC ${CMAKE_CURRENT_LIST_DIR})
add_subdirectory(util/payments)
