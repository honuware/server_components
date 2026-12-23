# Helpdesk Phase 2: the assistant's settings and limits, over the
# assistant_* tables (db_schema/assistant_tables.h).
target_sources(honuware_platform PRIVATE
    assistant_tier.h
    assistant_tier.cpp
    assistant_settings.h
    assistant_settings.cpp
    assistant_limits.h
    assistant_limits.cpp
)

target_sources(${HONUWARE_TESTS_TARGET} PUBLIC
    assistant_settings_test.cpp
    assistant_limits_test.cpp
)
