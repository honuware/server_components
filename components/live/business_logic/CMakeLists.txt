target_sources(honuware_live
    PRIVATE
    create_live_tables.h
    create_live_tables.cpp
    migration/live_migrations.h
    migration/live_migrations.cpp
)

target_sources(${HONUWARE_LIVE_TESTS_TARGET}
    PUBLIC
    create_live_tables_test.cpp
    migration/live_migrations_test.cpp
)

add_subdirectory(live)
