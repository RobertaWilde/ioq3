include_guard(GLOBAL)

include(utils/set_output_dirs)

set(DEMO_PACK_SOURCES
    ${SOURCE_DIR}/tools/demopack.c
    ${SOURCE_DIR}/qcommon/demo_codec.c
)

add_executable(q3demopack ${DEMO_PACK_SOURCES})
set_output_dirs(q3demopack)
