# honuware_video — the video catalog: tables, who can watch, share links and the
# /api/video* routes (Video Streaming Platform, W1). It sits one layer ABOVE
# honuware_platform and is OPT-IN: nothing below it knows it exists, and an app
# gets its tables, migrations, routes and tests only by calling for each
# (README, "Video"). Its include root is THIS directory, so
# `#include "db_schema/videos.h"` and `"business_logic/video/..."` resolve here.
#
# Its tests register into ${HONUWARE_VIDEO_TESTS_TARGET}, never
# ${HONUWARE_TESTS_TARGET}: that bag runs in every app that uses honuware.
target_include_directories(honuware_video PUBLIC ${CMAKE_CURRENT_LIST_DIR})
target_link_libraries(honuware_video PUBLIC ${PQXX_LIB} ${CROW_LIB})
target_link_libraries(${HONUWARE_VIDEO_TESTS_TARGET} PUBLIC ${PQXX_LIB} ${GTEST_LIB} ${CROW_LIB})

add_subdirectory(db_schema)
add_subdirectory(sql_util/table_helpers)
add_subdirectory(business_logic)
add_subdirectory(endpoints)
