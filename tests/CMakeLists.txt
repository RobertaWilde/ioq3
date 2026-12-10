if(WIN32)
    return()
endif()

find_package(Threads REQUIRED)

add_executable(nick_filter_test
    nick_filter_test.c
    ${SOURCE_DIR}/qcommon/nick_filter.c
    client_clean_name_baseline.c)
set_target_properties(nick_filter_test PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON)
target_include_directories(nick_filter_test PRIVATE ${SOURCE_DIR}/qcommon)
target_link_libraries(nick_filter_test PRIVATE Threads::Threads)
add_test(NAME nick_filter_test COMMAND nick_filter_test)

add_executable(nick_filter_bench
    nick_filter_bench.c
    ${SOURCE_DIR}/qcommon/nick_filter.c
    client_clean_name_baseline.c)
set_target_properties(nick_filter_bench PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON)
target_include_directories(nick_filter_bench PRIVATE ${SOURCE_DIR}/qcommon)
if(MSVC)
    target_compile_options(nick_filter_bench PRIVATE /O2)
else()
    target_compile_options(nick_filter_bench PRIVATE -O2)
endif()
target_link_libraries(nick_filter_bench PRIVATE Threads::Threads)
# The benchmark is a characterization/perf tool (run directly or via
# tests/run_nick_filter_checks.sh); the correctness suite is the CTest gate.
