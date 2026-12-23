target_sources(honuware_paypal
    PRIVATE
    paypal_client.h
    paypal_client.cpp
    paypal_client_cache.h
    paypal_client_cache.cpp
    paypal_webhook.h
    paypal_webhook.cpp
)

# The PayPal client's test double ships in honuware_testing, like Stripe's.
target_sources(honuware_testing
    PRIVATE
    paypal_client_test_util.h
    paypal_client_test_util.cpp
)

target_sources(${HONUWARE_TESTS_TARGET}
    PUBLIC
    paypal_client_test.cpp
    paypal_client_cache_test.cpp
    paypal_client_test_util_test.cpp
    paypal_webhook_test.cpp
)

target_link_libraries(honuware_paypal PUBLIC honuware_payments honuware_foundation ${LIBSODIUM_LIB})
