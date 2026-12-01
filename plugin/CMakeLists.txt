set(TARGET_NAME ${PLUGIN_TARGET_NAME})

# Notepad++ expects plugins\NppDOOM\NppDOOM.dll, so the target name is the DLL name.
add_library(${TARGET_NAME} SHARED)

target_sources(${TARGET_NAME} PRIVATE
    "src/plugin_dllmain.cc"
    "src/plugin_impl.cc"
    "src/plugin_impl.hh"
    "src/ascii_raster.hh"
    "src/console.hh"
    "src/scintilla_utils.hh"
    "src/utils.hh"

    "vendor/npp/menuCmdID.h"
    "vendor/npp/Notepad_plus_msgs.h"
    "vendor/npp/PluginInterface.h"
    "vendor/npp/Sci_Position.h"
    "vendor/npp/Scintilla.h"
)

target_compile_features(${TARGET_NAME} PRIVATE cxx_std_20)

# SYSTEM keeps the vendored headers' warnings out of ours.
target_include_directories(${TARGET_NAME} SYSTEM PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/vendor")

target_compile_definitions(${TARGET_NAME} PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)

target_compile_options(${TARGET_NAME} PRIVATE
    /Wall
    /wd5045
    /external:anglebrackets
    /external:W0
    /permissive-
    /sdl
)

target_link_libraries(${TARGET_NAME} PRIVATE ${BUILD_OPTIONS_TARGET_NAME})

# MJDOOM.dll is loaded at run time, not linked.
add_dependencies(${TARGET_NAME} ${ENGINE_DLL_TARGET_NAME})

install(TARGETS ${TARGET_NAME}
    RUNTIME DESTINATION ${PLUGIN_INSTALL_DIR}
    ARCHIVE EXCLUDE_FROM_ALL
)
install(FILES "$<TARGET_PDB_FILE:${TARGET_NAME}>" DESTINATION ${SYMBOLS_INSTALL_DIR})
