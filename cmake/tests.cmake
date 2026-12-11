# Standalone unit tests for engine utilities.  Not part of any shipped
# binary; enable with -DBUILD_TESTING=ON and run via ctest.

option(BUILD_TESTING "Build engine unit tests" OFF)

if(NOT BUILD_TESTING)
    return()
endif()

enable_testing()
find_package(Threads REQUIRED)

add_executable(q3-net-sync-test
    ${SOURCE_DIR}/tools/net_sync_test.c
    ${SOURCE_DIR}/qcommon/q_net_sync.c
    ${SOURCE_DIR}/qcommon/q_idempotent.c
)
target_include_directories(q3-net-sync-test PRIVATE ${SOURCE_DIR})
target_link_libraries(q3-net-sync-test PRIVATE Threads::Threads)
if(UNIX)
    target_link_libraries(q3-net-sync-test PRIVATE m)
endif()
add_test(NAME net_sync COMMAND q3-net-sync-test)

add_executable(q3-usercmd-roundtrip-test
    ${SOURCE_DIR}/tools/usercmd_roundtrip_test.c
    ${SOURCE_DIR}/qcommon/msg.c
    ${SOURCE_DIR}/qcommon/huffman.c
)
target_include_directories(q3-usercmd-roundtrip-test PRIVATE ${SOURCE_DIR})
add_test(NAME usercmd_roundtrip COMMAND q3-usercmd-roundtrip-test)
