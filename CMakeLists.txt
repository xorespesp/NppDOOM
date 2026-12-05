cmake_minimum_required(VERSION 3.28)

project(NppDOOM 
    VERSION 0.1.2 
    HOMEPAGE_URL "https://github.com/xorespesp/NppDOOM" 
    LANGUAGES C CXX
)

if (NOT WIN32 OR NOT MSVC)
    message(FATAL_ERROR "Unsupported platform.")
endif()

string(TOLOWER "${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}" COMPILER_ARCH)
if (DEFINED NPPDOOM_TARGET_ARCH AND NOT COMPILER_ARCH STREQUAL NPPDOOM_TARGET_ARCH)
    message(FATAL_ERROR "The preset builds for ${NPPDOOM_TARGET_ARCH}, but the compiler builds for ${COMPILER_ARCH}. Use the matching developer environment.")
endif()

# Target names
set(PLUGIN_TARGET_NAME ${PROJECT_NAME})
set(ENGINE_TARGET_NAME mjdoom)
set(ENGINE_DLL_TARGET_NAME ${ENGINE_TARGET_NAME}_dll)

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

set(COMMON_COMPILE_OPTIONS /utf-8)
set(COMMON_LINK_OPTIONS
    /PDBALTPATH:%_PDB%    # the DLL records only the PDB's file name, not the build path
    $<$<CONFIG:Release>:/DEBUG>
    $<$<CONFIG:Release>:/OPT:REF>
    $<$<CONFIG:Release>:/OPT:ICF>
)

option(NPPDOOM_ENABLE_STRICT_BUILD "Build our targets with every warning (/Wall) instead of /W4" OFF)
if (NPPDOOM_ENABLE_STRICT_BUILD)
    set(WARNING_OPTIONS /Wall /wd5045)
else()
    set(WARNING_OPTIONS /W4)
endif()
list(APPEND WARNING_OPTIONS /external:anglebrackets /external:W0)

add_subdirectory(engine)
add_subdirectory(plugin)

include(cmake/frame_test.cmake)

# Install license files
install(FILES "LICENSE" DESTINATION ${PLUGIN_INSTALL_DIR}/licenses)
install(FILES
    "resources/freedoom/COPYING.txt"
    "resources/freedoom/CREDITS.txt"
    DESTINATION ${PLUGIN_INSTALL_DIR}/licenses/freedoom
)
install(FILES "plugin/vendor/miniz/LICENSE" DESTINATION ${PLUGIN_INSTALL_DIR}/licenses/miniz)
install(FILES "plugin/vendor/nlohmann/LICENSE" DESTINATION ${PLUGIN_INSTALL_DIR}/licenses/nlohmann)
