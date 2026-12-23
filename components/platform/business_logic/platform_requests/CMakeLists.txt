# Helpdesk Phase 10: what studios ask the platform team, and the answers. Its
# table is db_schema/platform_requests.h and its routes endpoints/platform_requests.h.
target_sources(honuware_platform PRIVATE
    platform_request_mail.h
    platform_request_mail.cpp
)

target_sources(${HONUWARE_TESTS_TARGET} PUBLIC
    platform_request_mail_test.cpp
)
