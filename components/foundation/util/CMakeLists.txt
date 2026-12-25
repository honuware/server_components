# Phase 3.1: util core is the honuware_foundation component (no includes outside
# util/), now physically under components/foundation/util/. mail/secrets are
# honuware_services and square is honuware_square — both moved to their own
# component roots.
target_sources(honuware_foundation
    PRIVATE
    bind_address.h
    bind_address.cpp
    bounding_rect.h
    bounding_rect.cpp
    clock.h
    clock.cpp
    csv_writer.h
    csv_writer.cpp
    date_time_util.h
    date_time_util.cpp
    destructive_guard.h
    destructive_guard.cpp
    dns_record.h
    dns_record.cpp
    env.h
    env.cpp
    domain_name.h
    domain_name.cpp
    error_codes.h
    error_response.h
    error_response.cpp
    html_escape.h
    html_escape.cpp
    ical_generator.h
    ical_generator.cpp
    file_util.h
    file_util.cc
    json_util.h
    json_util.cpp
    json_value.h
    image_resize.h
    image_resize.cpp
    log_throttle.h
    log_throttle.cpp
    logging.h
    logging.cpp
    public_dns.h
    public_dns.cpp
    types.h
    types.cpp
    thread_pool.h
    thread_pool.cpp
    video_address.h
    video_address.cpp
    web_origin.h
    web_origin.cpp
)

# Makes the crafted image files the upload tests send. In honuware_testing, as
# the HTTP client's test double is, so the tests of every layer can use it.
target_sources(honuware_testing
    PRIVATE
    image_resize_test_util.h
    image_resize_test_util.cpp
)

target_sources(${HONUWARE_TESTS_TARGET}
    PUBLIC
    bind_address_test.cpp
    bounding_rect_test.cpp
    clock_test.cpp
    csv_writer_test.cpp
    date_time_util_test.cpp
    date_time_util_property_test.cpp
    destructive_guard_test.cpp
    dns_record_test.cpp
    domain_name_test.cpp
    env_test.cpp
    error_response_test.cpp
    html_escape_test.cpp
    ical_generator_test.cpp
    image_resize_test.cpp
    image_resize_test_util_test.cpp
    json_util_test.cpp
    json_value_test.cpp
    json_value_property_test.cpp
    log_throttle_test.cpp
    logging_test.cpp
    public_dns_test.cpp
    types_test.cpp
    types_property_test.cpp
    thread_pool_test.cpp
    video_address_test.cpp
    web_origin_test.cpp
)

# Phase 3.1: mail/, secrets/ (honuware_services) and square/ (honuware_square)
# moved out to components/services/ and components/square/. Only http (foundation)
# remains under this root.
add_subdirectory(http)
add_subdirectory(aws)

# Foundation owns the low-level Conan libs its public headers expose: Boost and
# Crow (json_value.h wraps crow::json), date, and the image codecs used by
# image_resize (PNG/JPEG/ZLIB). CURL is added by util/http.
#
# Phase 11.1: ${JPEG_LIB} is EXPLICIT. It used to be absent because libjpeg was
# reached transitively through libtiff, so JPEG decoding worked without any JPEG
# edge here. That made removing libtiff (Phase 11) silently break JPEG -- the
# format actually in use. The explicit edge landed first, verified by building,
# before ${TIFF_LIB} was removed. Do not "tidy" it away: nothing else pulls
# libjpeg in.
target_link_libraries(honuware_foundation PUBLIC ${BOOST_LIB} ${CROW_LIB} ${DATE_LIB} ${PNG_LIB} ${JPEG_LIB} ${ZLIB_LIB})

target_link_libraries(${HONUWARE_TESTS_TARGET} PUBLIC ${BOOST_LIB} ${DATE_LIB} ${PNG_LIB} ${JPEG_LIB} ${GTEST_LIB})