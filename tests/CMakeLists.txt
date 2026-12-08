add_executable(combo_timing_test
    combo_timing_test.c
    ${SOURCE_DIR}/game/g_combo.c
)

target_include_directories(combo_timing_test PRIVATE
    ${SOURCE_DIR}/game
)

set_target_properties(combo_timing_test PROPERTIES
    C_STANDARD 99
    C_STANDARD_REQUIRED ON
    INTERPROCEDURAL_OPTIMIZATION OFF
)

add_test(NAME combo_timing COMMAND combo_timing_test)
