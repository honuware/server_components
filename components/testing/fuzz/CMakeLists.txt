# Better using Claude for Agentic development, 6d.1: fuzz targets for the
# parsers that read request input (JSON, cookies, query strings) and for
# FormatString. See fuzz_targets.h.
#
# The targets and their fixed-input test build into the ordinary test bag on
# every platform. The libFuzzer executables build only when asked for, with
# clang: the Linux sanitizer gate configures with HONUWARE_BUILD_FUZZERS=ON.
target_sources(${HONUWARE_TESTS_TARGET}
    PUBLIC
    ${CMAKE_CURRENT_LIST_DIR}/fuzz_targets.h
    ${CMAKE_CURRENT_LIST_DIR}/fuzz_targets.cpp
    ${CMAKE_CURRENT_LIST_DIR}/fuzz_targets_test.cpp
)

option(HONUWARE_BUILD_FUZZERS "Build the libFuzzer executables (clang only)" OFF)

if(HONUWARE_BUILD_FUZZERS)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR "HONUWARE_BUILD_FUZZERS needs clang (libFuzzer); this is ${CMAKE_CXX_COMPILER_ID}")
    endif()
    foreach(name IN ITEMS Json Cookies QueryString FormatString)
        string(TOLOWER "${name}" lower)
        if(lower STREQUAL "querystring")
            set(lower "query_string")
        elseif(lower STREQUAL "formatstring")
            set(lower "format_string")
        endif()
        set(target honuware_fuzz_${lower})
        add_executable(${target}
            ${CMAKE_CURRENT_LIST_DIR}/fuzz_main.cpp
            ${CMAKE_CURRENT_LIST_DIR}/fuzz_targets.h
            ${CMAKE_CURRENT_LIST_DIR}/fuzz_targets.cpp)
        target_compile_definitions(${target} PRIVATE HONUWARE_FUZZ_TARGET=Fuzz::Fuzz${name})
        target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_LIST_DIR}/..)
        # The sanitizers themselves come from the build's flags; this adds
        # libFuzzer's coverage instrumentation and its main().
        target_compile_options(${target} PRIVATE -fsanitize=fuzzer)
        target_link_options(${target} PRIVATE -fsanitize=fuzzer)
        target_link_libraries(${target} PRIVATE honuware_platform)
    endforeach()
endif()
