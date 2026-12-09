if(WIN32)
    return()
endif()

find_package(Threads REQUIRED)

add_executable(chat_channel_test
    chat_channel_test.c
    ${SOURCE_DIR}/qcommon/chat_channel.c)
set_target_properties(chat_channel_test PROPERTIES C_STANDARD 11)
target_link_libraries(chat_channel_test PRIVATE Threads::Threads)
add_test(NAME chat_channel_test COMMAND chat_channel_test)

add_executable(chat_channel_bench
    chat_channel_bench.c
    ${SOURCE_DIR}/qcommon/chat_channel.c)
if(MSVC)
    target_compile_options(chat_channel_bench PRIVATE /O2)
else()
    target_compile_options(chat_channel_bench PRIVATE -O2)
endif()
target_link_libraries(chat_channel_bench PRIVATE Threads::Threads)
add_test(NAME chat_channel_bench COMMAND chat_channel_bench)
