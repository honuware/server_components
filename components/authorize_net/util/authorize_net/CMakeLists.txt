target_sources(honuware_authorize_net
    PRIVATE
    authorize_net_json.h
    authorize_net_json.cpp
    authorize_net_client.h
    authorize_net_client.cpp
    authorize_net_webhook.h
    authorize_net_webhook.cpp
)

# The Authorize.Net client's test double ships in honuware_testing, like Stripe's.
target_sources(honuware_testing
    PRIVATE
    authorize_net_client_test_util.h
    authorize_net_client_test_util.cpp
)

target_sources(${HONUWARE_TESTS_TARGET}
    PUBLIC
    authorize_net_json_test.cpp
    authorize_net_client_test.cpp
    authorize_net_client_test_util_test.cpp
    authorize_net_webhook_test.cpp
)

target_link_libraries(honuware_authorize_net PUBLIC honuware_payments honuware_foundation ${LIBSODIUM_LIB})
