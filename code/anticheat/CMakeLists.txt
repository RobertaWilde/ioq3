if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.25)
    project(ac_evidence C)
    enable_testing()
endif()

add_library(ac_evidence STATIC ac_evidence.c)
target_include_directories(ac_evidence PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")

if(CMAKE_C_COMPILER_ID STREQUAL "GNU" OR CMAKE_C_COMPILER_ID MATCHES "^(Apple)?Clang$")
    target_compile_options(ac_evidence PRIVATE
        -Wall -Wextra -Wshadow -Wstrict-prototypes -Wformat=2 -Wformat-security)
endif()

add_executable(ac_evidence_tests ac_evidence_test.c)
target_link_libraries(ac_evidence_tests PRIVATE ac_evidence)

if(CMAKE_C_COMPILER_ID STREQUAL "GNU" OR CMAKE_C_COMPILER_ID MATCHES "^(Apple)?Clang$")
    target_compile_options(ac_evidence_tests PRIVATE
        -Wall -Wextra -Wshadow -Wstrict-prototypes -Wformat=2 -Wformat-security)
endif()

add_test(NAME ac_evidence_chain COMMAND ac_evidence_tests)
set_tests_properties(ac_evidence_chain PROPERTIES TIMEOUT 120)
