target_sources(honuware_live
    PRIVATE
    live_participants.h
    live_participants.cpp
    live_sessions.h
    live_sessions.cpp
    live_signals.h
    live_signals.cpp
)

target_sources(${HONUWARE_LIVE_TESTS_TARGET}
    PUBLIC
    live_participants_test.cpp
    live_sessions_test.cpp
    live_signals_test.cpp
    live_table_test_support.h
    live_table_test_support.cpp
)
