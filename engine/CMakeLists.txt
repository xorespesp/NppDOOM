set(TARGET_NAME ${ENGINE_DLL_TARGET_NAME})

add_subdirectory(src/mjdoom)

add_library(${TARGET_NAME} SHARED)

target_sources(${TARGET_NAME} PRIVATE
    "src/dllmain.c"
    "src/MJDOOM.def"
    "src/MJDOOM.rc"
)

target_compile_features(${TARGET_NAME} PRIVATE c_std_17)
target_compile_options(${TARGET_NAME} PRIVATE ${COMMON_COMPILE_OPTIONS} ${WARNING_OPTIONS})
target_link_options(${TARGET_NAME} PRIVATE ${COMMON_LINK_OPTIONS})

target_link_libraries(${TARGET_NAME} PRIVATE ${ENGINE_TARGET_NAME})

# The plugin loads MJDOOM.dll by name.
set_target_properties(${TARGET_NAME} PROPERTIES OUTPUT_NAME "MJDOOM")

install(TARGETS ${TARGET_NAME}
    RUNTIME DESTINATION ${PLUGIN_INSTALL_DIR}
    ARCHIVE EXCLUDE_FROM_ALL
)
install(FILES "$<TARGET_PDB_FILE:${TARGET_NAME}>" DESTINATION ${SYMBOLS_INSTALL_DIR})
