target_sources(honuware_video
    PRIVATE
    create_video_tables.h
    create_video_tables.cpp
    migration/video_migrations.h
    migration/video_migrations.cpp
)

target_sources(${HONUWARE_VIDEO_TESTS_TARGET}
    PUBLIC
    video_seed_data_test.cpp
    migration/video_migrations_test.cpp
)

add_subdirectory(video)
