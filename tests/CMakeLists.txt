add_executable(spectator_delay_test
    ${SOURCE_DIR}/client/cl_spectator_delay.c
    spectator_delay_test.c)

target_include_directories(spectator_delay_test PRIVATE
    ${SOURCE_DIR}/qcommon
    ${SOURCE_DIR}/client)
