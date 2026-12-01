cmake_minimum_required(VERSION 3.28)

project(NppDOOM VERSION 0.1.0 LANGUAGES C CXX)

if (NOT WIN32 OR NOT MSVC)
    message(FATAL_ERROR "Unsupported platform.")
endif()

# Target names, shared with the subdirectories.
set(BUILD_OPTIONS_TARGET_NAME ${PROJECT_NAME}_build_options)
set(ENGINE_TARGET_NAME mjdoom)
set(ENGINE_DLL_TARGET_NAME mjdoom_dll)
set(PLUGIN_TARGET_NAME ${PROJECT_NAME})

# Must match the plugin DLL name. (Notepad++ only loads plugins\<name>\<name>.dll)
set(PLUGIN_INSTALL_DIR ${PLUGIN_TARGET_NAME})
set(SYMBOLS_INSTALL_DIR symbols)

# Static CRT DLL
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
# PDB files
set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "ProgramDatabase")
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
# The plugin loads MJDOOM.dll from its own folder.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

add_library(${BUILD_OPTIONS_TARGET_NAME} INTERFACE)
target_compile_options(${BUILD_OPTIONS_TARGET_NAME} INTERFACE /utf-8)
target_link_options(${BUILD_OPTIONS_TARGET_NAME} INTERFACE
    $<$<CONFIG:Release>:/DEBUG>
    $<$<CONFIG:Release>:/OPT:REF>
    $<$<CONFIG:Release>:/OPT:ICF>
)

add_subdirectory(engine)
add_subdirectory(plugin)

install(FILES "resources/freedoom/freedoom1.wad" DESTINATION ${PLUGIN_INSTALL_DIR})

# Notices that have to ship with the binaries.
install(FILES "LICENSE" DESTINATION ${PLUGIN_INSTALL_DIR}/licenses)
install(FILES
    "resources/freedoom/COPYING.txt"
    "resources/freedoom/CREDITS.txt"
    DESTINATION ${PLUGIN_INSTALL_DIR}/licenses/freedoom
)
