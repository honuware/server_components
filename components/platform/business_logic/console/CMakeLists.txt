# What must be right before the platform's console exists: the code that opens it,
# the one-time way into a client's site, and the totals counted each night. The
# tables are db_schema/{operator_codes,support_access,site_daily_totals}.h.
target_sources(honuware_platform PRIVATE
    authenticator_code.h
    authenticator_code.cpp
    operator_code_check.h
    operator_code_check.cpp
    site_totals.h
    site_totals.cpp
    support_rules.h
    support_rules.cpp
    support_sign_in.h
    support_sign_in.cpp
)

target_sources(${HONUWARE_TESTS_TARGET} PUBLIC
    authenticator_code_test.cpp
    operator_code_check_test.cpp
    site_totals_test.cpp
    support_rules_test.cpp
    support_sign_in_test.cpp
)
