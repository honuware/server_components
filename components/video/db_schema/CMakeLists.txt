target_sources(honuware_video
    PRIVATE
    make_video_tables.h
    make_video_tables.cpp
    video_access_permissions.h
    video_access_permissions.cpp
    video_share_links.h
    video_share_links.cpp
    video_sources.h
    video_sources.cpp
    videos.h
    videos.cpp
)

target_sources(${HONUWARE_VIDEO_TESTS_TARGET}
    PUBLIC
    video_schema_test.cpp
)
