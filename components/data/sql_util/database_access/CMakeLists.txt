target_sources(honuware_data
    PRIVATE
    bytea.h
    bytea.cpp
    column_list_cache.h
    column_list_cache.cpp
    database_crud_helpers.h
    database_crud_helpers.cpp
    database_helper.h
    database_helper.cpp
    database_helper_base.h    
    database_helper_init.h
    database_helper_init.cpp
    database_metadata.h
    database_metadata.cpp
    database_util.h
    database_util.cpp
    db_and_table_operations.h
    db_and_table_operations.cpp
    extensions.h
    extensions.cpp
    pooled_transaction_provider.h
    pooled_transaction_provider.cpp
    production_transaction_provider.h
    production_transaction_provider.cpp
    schema_check.h
    schema_check.cpp
    transaction.h
    transaction_impl.h
    transaction_impl.cpp
    transaction_provider.h
)

target_sources(${HONUWARE_TESTS_TARGET}
    PUBLIC
    bytea_test.cpp
    column_list_cache_test.cpp
    database_crud_helpers_priv.h
    database_crud_helpers_test.cpp
    database_helper_init_test.cpp
    database_metadata_test.cpp
    database_util_test.cpp
    db_and_table_operations_test.cpp
    extensions_test.cpp
    pooled_transaction_provider_test.cpp
    production_transaction_provider_test.cpp
    schema_check_test.cpp
    transaction_impl_test.cpp
)

target_link_libraries(honuware_data PUBLIC ${BOOST_LIB} ${CURL_LIB} ${CROW_LIB} ${PQXX_LIB})

target_link_libraries(${HONUWARE_TESTS_TARGET} PUBLIC  ${PQXX_LIB} ${GTEST_LIB})