set(TARGET_NAME ${ENGINE_TARGET_NAME})
set(ENGINE_OPTIONS_TARGET_NAME ${TARGET_NAME}_build_options)
set(UPSTREAM_TARGET_NAME ${TARGET_NAME}_upstream)

add_library(${ENGINE_OPTIONS_TARGET_NAME} INTERFACE)
target_compile_features(${ENGINE_OPTIONS_TARGET_NAME} INTERFACE c_std_17)
# Force-included `mj_crt.h` sends console output to the host `log` and turns `exit` into an engine stop.
target_compile_options(${ENGINE_OPTIONS_TARGET_NAME} INTERFACE "/FI${CMAKE_CURRENT_SOURCE_DIR}/mj_crt.h")
target_compile_definitions(${ENGINE_OPTIONS_TARGET_NAME} INTERFACE
    MJDOOM
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS
    _CRT_NONSTDC_NO_DEPRECATE
)
target_include_directories(${ENGINE_OPTIONS_TARGET_NAME} INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(${ENGINE_OPTIONS_TARGET_NAME} INTERFACE ${BUILD_OPTIONS_TARGET_NAME})

add_library(${UPSTREAM_TARGET_NAME} OBJECT)
target_sources(${UPSTREAM_TARGET_NAME} PRIVATE
    "aes_prng.c"
    "am_map.c"
    "d_event.c"
    "d_items.c"
    "d_iwad.c"
    "d_loop.c"
    "d_main.c"
    "d_mode.c"
    "d_net.c"
    "deh_ammo.c"
    "deh_bexstr.c"
    "deh_cheat.c"
    "deh_doom.c"
    "deh_frame.c"
    "deh_io.c"
    "deh_main.c"
    "deh_mapping.c"
    "deh_misc.c"
    "deh_ptr.c"
    "deh_sound.c"
    "deh_str.c"
    "deh_text.c"
    "deh_thing.c"
    "deh_weapon.c"
    "doomdef.c"
    "doomstat.c"
    "dstrings.c"
    "f_finale.c"
    "f_wipe.c"
    "g_game.c"
    "hu_lib.c"
    "hu_stuff.c"
    "i_glob.c"
    "i_system.c"
    "info.c"
    "m_argv.c"
    "m_bbox.c"
    "m_cheat.c"
    "m_config.c"
    "m_controls.c"
    "m_fixed.c"
    "m_menu.c"
    "m_misc.c"
    "m_random.c"
    "memio.c"
    "net_client.c"
    "net_common.c"
    "net_io.c"
    "net_loop.c"
    "net_packet.c"
    "net_petname.c"
    "net_query.c"
    "net_server.c"
    "net_structrw.c"
    "p_ceilng.c"
    "p_doors.c"
    "p_enemy.c"
    "p_floor.c"
    "p_inter.c"
    "p_lights.c"
    "p_map.c"
    "p_maputl.c"
    "p_mobj.c"
    "p_plats.c"
    "p_pspr.c"
    "p_saveg.c"
    "p_setup.c"
    "p_sight.c"
    "p_spec.c"
    "p_switch.c"
    "p_telept.c"
    "p_tick.c"
    "p_user.c"
    "r_bsp.c"
    "r_data.c"
    "r_draw.c"
    "r_main.c"
    "r_plane.c"
    "r_segs.c"
    "r_sky.c"
    "r_things.c"
    "s_sound.c"
    "sha1.c"
    "sounds.c"
    "st_lib.c"
    "st_stuff.c"
    "statdump.c"
    "tables.c"
    "v_diskicon.c"
    "v_video.c"
    "w_checksum.c"
    "w_file.c"
    "w_file_stdc.c"
    "w_file_win32.c"
    "w_main.c"
    "w_merge.c"
    "w_wad.c"
    "wi_stuff.c"
    "win_opendir.c"
    "z_zone.c"
)

target_compile_options(${UPSTREAM_TARGET_NAME} PRIVATE
    /W4
    /external:anglebrackets
    /external:W0
)

target_link_libraries(${UPSTREAM_TARGET_NAME} PRIVATE ${ENGINE_OPTIONS_TARGET_NAME})


# Links into MJDOOM.dll, or straight into any other host binary.
add_library(${TARGET_NAME} STATIC)
target_sources(${TARGET_NAME} PRIVATE
    "mj_api.c"
    "mj_gbuffer.c"
    "mj_log.c"
    "mj_sound.c"
    "mj_stubs.c"
    "mj_timer.c"
    "mj_video.c"
    "mj_iwad.c"
)

target_compile_options(${TARGET_NAME} PRIVATE
    /Wall
    /wd5045
    /external:anglebrackets
    /external:W0
)

# Hosts include mjdoom.h from here.
target_include_directories(${TARGET_NAME} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(${TARGET_NAME} PRIVATE
    ${ENGINE_OPTIONS_TARGET_NAME}
    ${UPSTREAM_TARGET_NAME}
)
