# Engine frame test: CI hashes the engine's frames on each CPU and compares them.

# Hashes every frame of the attract demo. Built only on request.
set(FRAME_HASHER_TARGET_NAME ${ENGINE_TARGET_NAME}_frame_hasher)
add_executable(${FRAME_HASHER_TARGET_NAME} EXCLUDE_FROM_ALL "${PROJECT_SOURCE_DIR}/test/mjdoom_frame_hasher.cc")
target_compile_features(${FRAME_HASHER_TARGET_NAME} PRIVATE cxx_std_20)
target_compile_options(${FRAME_HASHER_TARGET_NAME} PRIVATE ${COMMON_COMPILE_OPTIONS} ${WARNING_OPTIONS})
target_compile_definitions(${FRAME_HASHER_TARGET_NAME} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_include_directories(${FRAME_HASHER_TARGET_NAME} PRIVATE "${PROJECT_SOURCE_DIR}/engine/src")
# It loads MJDOOM.dll at run time, so the DLL is only a build-order dependency.
add_dependencies(${FRAME_HASHER_TARGET_NAME} ${ENGINE_DLL_TARGET_NAME})
