target_sources(honuware_payments
    PRIVATE
    processor_kind.h
    processor_kind.cpp
    processor_client.h
    processor_client.cpp
    processor_clients.h
    processor_clients.cpp
    decimal_amount.h
    decimal_amount.cpp
    processor_settings.h
    processor_settings.cpp
)

target_sources(honuware_testing
    PRIVATE
    processor_client_test_util.h
    processor_client_test_util.cpp
)

target_sources(${HONUWARE_TESTS_TARGET}
    PUBLIC
    processor_kind_test.cpp
    processor_client_test.cpp
    processor_clients_test.cpp
    processor_client_test_util_test.cpp
    processor_settings_test.cpp
    decimal_amount_test.cpp
)

target_link_libraries(honuware_payments PUBLIC honuware_foundation)
