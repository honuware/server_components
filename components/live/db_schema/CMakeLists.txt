target_sources(honuware_live
    PRIVATE
    live_participants.h
    live_participants.cpp
    live_sessions.h
    live_sessions.cpp
    live_signals.h
    live_signals.cpp
    make_live_tables.h
    make_live_tables.cpp
)

target_sources(${HONUWARE_LIVE_TESTS_TARGET}
    PUBLIC
    live_schema_test.cpp
)
