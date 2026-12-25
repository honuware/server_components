# Phase 3.1.6: endpoint_test_helper — the reusable endpoint test harness (builds a
# WebApp with the framework test doubles and collects routes) — moved here from
# src/endpoints/. It is app-free (the app-side test main anchors
# Endpoints::RegisterAllEndpoints) and ships in honuware_testing. Kept under an
# endpoints/ subdir so its include prefix stays "endpoints/endpoint_test_helper.h".
target_sources(honuware_testing
    PRIVATE
    console_test_helper.h
    endpoint_test_helper.h
    endpoint_test_helper.cpp
    password_rules_test_util.h
    password_rules_test_util.cpp
    route_census.h
    route_census.cpp
)

# PUBLIC, like every *_test.cpp in the bag: the source compiles into each test
# executable that links honuware_tests, so the linker can't drop its TESTs.
# route_census_test.cpp also carries the framework's public-route list, which
# must be in the same executable as the app's.
target_sources(${HONUWARE_TESTS_TARGET}
    PUBLIC
    endpoint_test_helper_test.cpp
    route_census_test.cpp
)
