# Standalone unit tests for engine utilities.  Not part of any shipped
# binary; enable with -DBUILD_TESTING=ON and run via ctest.

option(BUILD_TESTING "Build engine unit tests" OFF)

if(NOT BUILD_TESTING)
    return()
endif()

enable_testing()

add_executable(q3-idempotency-test
    ${SOURCE_DIR}/tools/idm_test.c
    ${SOURCE_DIR}/qcommon/q_idempotent.c
)
target_include_directories(q3-idempotency-test PRIVATE ${SOURCE_DIR})
add_test(NAME idempotency COMMAND q3-idempotency-test)

add_executable(q3-usercmd-serialization-test
    ${SOURCE_DIR}/tools/idm_msg_test.c
    ${SOURCE_DIR}/qcommon/msg.c
)
target_include_directories(q3-usercmd-serialization-test PRIVATE ${SOURCE_DIR})
add_test(NAME usercmd-serialization COMMAND q3-usercmd-serialization-test)
