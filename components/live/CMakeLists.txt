# honuware_live — live sessions: the broadcasts a site schedules, the viewers who
# ask to join one on camera, and the mailbox that lets a guest and the host connect
# directly (Video Streaming Platform, W8). It sits one layer ABOVE honuware_video
# and is OPT-IN the same way: nothing below it knows it exists, and an app gets its
# tables, migrations, routes and tests only by calling for each (README, "Live").
# Its include root is THIS directory.
#
# Its tests register into ${HONUWARE_LIVE_TESTS_TARGET}, never
# ${HONUWARE_TESTS_TARGET}: that bag runs in every app that uses honuware.
#
# OpenSSL is for the relay's HMAC-SHA1, which libsodium doesn't have.
target_include_directories(honuware_live PUBLIC ${CMAKE_CURRENT_LIST_DIR})
target_link_libraries(honuware_live PUBLIC ${PQXX_LIB} ${CROW_LIB} ${OPENSSL_LIB})
target_link_libraries(${HONUWARE_LIVE_TESTS_TARGET} PUBLIC ${PQXX_LIB} ${GTEST_LIB} ${CROW_LIB})

add_subdirectory(db_schema)
add_subdirectory(sql_util/table_helpers)
add_subdirectory(business_logic)
add_subdirectory(endpoints)
