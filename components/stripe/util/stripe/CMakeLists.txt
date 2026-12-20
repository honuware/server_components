target_sources(honuware_stripe
    PRIVATE
    stripe_form.h
    stripe_form.cpp
    stripe_client.h
    stripe_client.cpp
    stripe_webhook.h
    stripe_webhook.cpp
)

# The Stripe client's test double ships in honuware_testing, like Square's.
target_sources(honuware_testing
    PRIVATE
    stripe_client_test_util.h
    stripe_client_test_util.cpp
)

target_sources(${HONUWARE_TESTS_TARGET}
    PUBLIC
    stripe_form_test.cpp
    stripe_client_test.cpp
    stripe_client_test_util_test.cpp
    stripe_webhook_test.cpp
)

target_link_libraries(honuware_stripe PUBLIC honuware_payments honuware_foundation ${LIBSODIUM_LIB})
