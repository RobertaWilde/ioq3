include_guard(GLOBAL)

option(BUILD_TESTING "Build engine unit tests" OFF)

if(NOT BUILD_TESTING)
    return()
endif()

enable_testing()

set(DEMO_CODEC_TEST_SOURCES
    ${SOURCE_DIR}/tools/demo_codec_test.c
    ${SOURCE_DIR}/qcommon/demo_codec.c
)

add_executable(q3-demo-codec-test ${DEMO_CODEC_TEST_SOURCES})
add_test(NAME demo_codec
    COMMAND $<TARGET_FILE:q3-demo-codec-test>)
add_test(NAME demo_pack_help
    COMMAND $<TARGET_FILE:q3demopack> help)
