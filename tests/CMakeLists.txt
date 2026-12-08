add_executable(spectator_visibility_test
    spectator_visibility_test.c
)

target_include_directories(spectator_visibility_test PRIVATE
    ${SOURCE_DIR}
)

set_target_properties(spectator_visibility_test PROPERTIES
    C_STANDARD 99
    C_STANDARD_REQUIRED ON
    INTERPROCEDURAL_OPTIMIZATION OFF
)

add_test(NAME spectator_visibility COMMAND spectator_visibility_test)

add_executable(sv_snapshot_integration_test
    sv_snapshot_integration_test.c
)

target_include_directories(sv_snapshot_integration_test PRIVATE
    ${SOURCE_DIR}
)

set_target_properties(sv_snapshot_integration_test PROPERTIES
    C_STANDARD 99
    C_STANDARD_REQUIRED ON
    INTERPROCEDURAL_OPTIMIZATION OFF
)

add_test(NAME sv_snapshot_integration COMMAND sv_snapshot_integration_test)
