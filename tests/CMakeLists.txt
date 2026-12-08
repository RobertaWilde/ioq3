add_executable(entity_creation_order_test
    entity_creation_order_test.c
)

target_include_directories(entity_creation_order_test PRIVATE
    ${SOURCE_DIR}
)

set_target_properties(entity_creation_order_test PROPERTIES
    C_STANDARD 99
    C_STANDARD_REQUIRED ON
    INTERPROCEDURAL_OPTIMIZATION OFF
)

add_test(NAME entity_creation_order COMMAND entity_creation_order_test)

add_custom_target(entity_creation_order_runner
    COMMAND ${CMAKE_COMMAND} -E env
        TMPDIR=${CMAKE_BINARY_DIR}
        bash ${CMAKE_SOURCE_DIR}/tests/run_entity_creation_order_tests.sh
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    COMMENT "Run entity creation order tests and cg_snapshot syntax check"
    VERBATIM
)
