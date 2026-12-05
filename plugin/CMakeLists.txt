set(TARGET_NAME ${PLUGIN_TARGET_NAME})

# Notepad++ expects plugins\NppDOOM\NppDOOM.dll, so the target name is the DLL name.
add_library(${TARGET_NAME} SHARED)

set(BUILTIN_IWAD_ZIP "${CMAKE_CURRENT_BINARY_DIR}/builtin_iwad.zip")
add_custom_command(
    OUTPUT "${BUILTIN_IWAD_ZIP}"
    COMMAND "${CMAKE_COMMAND}" -E tar cf "${BUILTIN_IWAD_ZIP}" --format=zip "freedoom1.wad"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/resources/freedoom"
    DEPENDS "${CMAKE_SOURCE_DIR}/resources/freedoom/freedoom1.wad"
    VERBATIM
)
configure_file("src/nppdoom_version.h.in" "${CMAKE_CURRENT_BINARY_DIR}/nppdoom_version.h" @ONLY)
configure_file("src/NppDOOM.rc.in" "${CMAKE_CURRENT_BINARY_DIR}/NppDOOM.rc" @ONLY)
# rc.exe doesn't report the zip as an input, so this rebuilds the resource when the zip changes.
set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/NppDOOM.rc" PROPERTIES OBJECT_DEPENDS "${BUILTIN_IWAD_ZIP}")

target_sources(${TARGET_NAME} PRIVATE
    "src/plugin_dllmain.cc"
    "src/plugin.cc"
    "src/plugin.hh"
    "src/plugin_config.cc"
    "src/plugin_config.hh"
    "src/about_dialog.cc"
    "src/about_dialog.hh"
    "src/doom_player.cc"
    "src/doom_player.hh"
    "src/doom_session.cc"
    "src/doom_session.hh"
    "src/exception_guard.hh"
    "src/iwad_source.cc"
    "src/iwad_source.hh"
    "src/key_router.cc"
    "src/key_router.hh"
    "src/rasterizer.cc"
    "src/rasterizer.hh"
    "src/logger.cc"
    "src/logger.hh"
    "src/npp_utils.hh"
    "src/play_target.cc"
    "src/play_target.hh"
    "src/render_context.cc"
    "src/render_context.hh"
    "src/sci_control.hh"
    "src/settings_dialog.cc"
    "src/settings_dialog.hh"
    "src/utils.hh"
    "src/resource.h"
    "${CMAKE_CURRENT_BINARY_DIR}/NppDOOM.rc"

    "vendor/npp/menuCmdID.h"
    "vendor/npp/Notepad_plus_msgs.h"
    "vendor/npp/PluginInterface.h"
    "vendor/npp/Sci_Position.h"
    "vendor/npp/Scintilla.h"
    "vendor/nlohmann/json.hpp"
)

target_compile_features(${TARGET_NAME} PRIVATE cxx_std_20)

# `SYSTEM` keeps the vendored headers' warnings out of ours.
target_include_directories(${TARGET_NAME} SYSTEM PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/vendor")
target_include_directories(${TARGET_NAME} PRIVATE "${CMAKE_SOURCE_DIR}/engine/src" "${CMAKE_CURRENT_BINARY_DIR}")

target_compile_definitions(${TARGET_NAME} PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)

target_compile_options(${TARGET_NAME} PRIVATE
    ${COMMON_COMPILE_OPTIONS}
    ${WARNING_OPTIONS}
    /permissive-
    /sdl
)
target_link_options(${TARGET_NAME} PRIVATE ${COMMON_LINK_OPTIONS})

add_library(${TARGET_NAME}_miniz STATIC "vendor/miniz/miniz.c")
target_compile_definitions(${TARGET_NAME}_miniz PUBLIC
    MINIZ_NO_STDIO
    MINIZ_NO_TIME
    MINIZ_NO_DEFLATE_APIS
    MINIZ_NO_ZLIB_COMPATIBLE_NAMES
)
target_compile_options(${TARGET_NAME}_miniz PRIVATE ${COMMON_COMPILE_OPTIONS})

target_link_libraries(${TARGET_NAME} PRIVATE ${TARGET_NAME}_miniz comctl32)

# MJDOOM.dll is loaded at run time, not linked.
add_dependencies(${TARGET_NAME} ${ENGINE_DLL_TARGET_NAME})

install(TARGETS ${TARGET_NAME}
    RUNTIME DESTINATION ${PLUGIN_INSTALL_DIR}
    ARCHIVE EXCLUDE_FROM_ALL
)
install(FILES "$<TARGET_PDB_FILE:${TARGET_NAME}>" DESTINATION ${SYMBOLS_INSTALL_DIR})
