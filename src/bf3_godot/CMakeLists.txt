add_library(bf3_godot SHARED
    src/register_types.cpp
    src/game_session.cpp
    src/game_session.h
    src/godot_util.cpp
    src/godot_util.h
    src/render_bridge.cpp
    src/render_bridge.h
)
target_sources(bf3_godot PRIVATE
    src/bf3_localisation.cpp
    src/bf3_localisation.h
    src/weapon_inspector.cpp
    src/weapon_inspector.h
)
target_sources(bf3_godot PRIVATE
    src/collision_overlay.cpp
    src/collision_overlay.h
)
target_sources(bf3_godot PRIVATE
    src/godot_cache.cpp
    src/godot_cache.h
)
target_link_libraries(bf3_godot PRIVATE godot-cpp bf3_host bf3_core bf3_sim bf3_net bf3_anim bf3_render)
openbf3_module(bf3_godot)
target_link_options(bf3_godot PRIVATE /INCREMENTAL:NO)

get_target_property(GODOTCPP_SUFFIX godot-cpp GODOTCPP_SUFFIX)
set_target_properties(bf3_godot PROPERTIES
    PREFIX "lib"
    OUTPUT_NAME "openbf3${GODOTCPP_SUFFIX}"
    RUNTIME_OUTPUT_DIRECTORY "$<1:${OPENBF3_GODOT_PROJECT}/bin>"
    LIBRARY_OUTPUT_DIRECTORY "$<1:${OPENBF3_GODOT_PROJECT}/bin>"
    ARCHIVE_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/lib>"
    PDB_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/pdb>"
)

target_sources(bf3_godot PRIVATE
    src/level_session.cpp
    src/level_session.h
    src/level_upload.cpp
    src/level_upload.h
    src/placed_decal_draw.cpp
    src/placed_decal_draw.h
    src/level_lights.cpp
    src/level_lights.h
    src/fp_camera.cpp
    src/fp_camera.h
    src/input_mapper.cpp
    src/input_mapper_vehicle.cpp
    src/input_mapper.h
    src/match_host.cpp
    src/match_host.h
    src/native_loading.cpp
    src/native_loading.h
)
target_link_libraries(bf3_godot PRIVATE psapi)

target_sources(bf3_godot PRIVATE
    src/crowd_scene.cpp
    src/crowd_scene.h
    src/skin_upload.cpp
    src/skin_upload.h
)

target_sources(bf3_godot PRIVATE
    src/look_bridge.cpp
    src/look_bridge.h
    src/dynamic_probes.cpp
    src/dynamic_probes.h
    src/surface_light_bridge.cpp
    src/surface_light_bridge.h
    src/terrain_scatter.cpp
    src/terrain_scatter.h
    src/terrain_detail.cpp
    src/terrain_detail.h
    src/terrain_page.cpp
    src/terrain_page.h
    src/exposure_effect.cpp
    src/exposure_effect.h
    src/ao_effect.cpp
    src/ao_effect.h
    src/rd_compute.cpp
    src/rd_compute.h
    src/look_screen_pass.cpp
    src/look_screen_pass.h
    src/memory_report.cpp
    src/memory_report.h
    src/texture_ledger.cpp
    src/texture_ledger.h
)

target_sources(bf3_godot PRIVATE
    src/nav_overlay.cpp
    src/nav_overlay.h
)

target_sources(bf3_godot PRIVATE
    src/ui_assets.cpp
    src/ui_assets.h
    src/swf_view.cpp
    src/swf_view.h
    src/ui_textures.cpp
    src/ui_textures.h
)

target_sources(bf3_godot PRIVATE
    src/minimap_hud.cpp
    src/minimap_hud.h
    src/minimap_control.cpp
    src/minimap_control.h
    src/world_icons.cpp
    src/world_icons.h
)

target_sources(bf3_godot PRIVATE
    src/catalog_weapons.cpp
    src/catalog_weapons.h
    src/viewmodel.cpp
    src/viewmodel.h
    src/vm_script.cpp
    src/vm_script.h
)

target_sources(bf3_godot PRIVATE
    src/fx_renderer.cpp
    src/fx_meshes.cpp
    src/fx_renderer.h
)
target_link_libraries(bf3_godot PRIVATE bf3_fx)

target_sources(bf3_godot PRIVATE
    src/hud_items.cpp
    src/hud_items.h
    src/native_hud.cpp
    src/native_hud.h
    src/native_flow.cpp
    src/native_flow.h
    src/native_screens.cpp
    src/native_screens.h
    src/deploy_screens.cpp
    src/deploy_screens.h
    src/native_eor.cpp
    src/native_eor.h
    src/ui_screen_host.h
    src/ui_screen_records.cpp
    src/ui_screen_records.h
    src/native_tags.cpp
    src/native_tags.h
    src/commo_frame.cpp
    src/commo_frame.h
    src/native_rose.cpp
    src/native_rose.h
    src/native_hud_moments.h
)

target_sources(bf3_godot PRIVATE
    src/audio_stream.cpp
    src/audio_stream.h
)
target_link_libraries(bf3_godot PRIVATE bf3_audio bf3_client_audio)

target_sources(bf3_godot PRIVATE
    src/game_frame.h
    src/game_audio.h
    src/game_fx.h
    src/game_crowd.h
    src/m2a_check.h
    src/level_session_game.h
    src/level_session_game.cpp
    src/viewmodel_muzzle.h
    src/viewmodel_muzzle.cpp
)

target_sources(bf3_godot PRIVATE
    src/game_crowd.cpp
    src/game_crowd_items.h
)

target_sources(bf3_godot PRIVATE
    src/game_deployables.h
    src/game_vehicles.cpp
    src/game_vehicles.h
    src/game_deployables.cpp
    src/vehicle_looks.cpp
    src/vehicle_looks.h
)

target_sources(bf3_godot PRIVATE
    src/look_material.cpp
    src/look_material.h
)

target_sources(bf3_godot PRIVATE
    src/game_audio.cpp
)

target_sources(bf3_godot PRIVATE
    src/loading_music_player.cpp
    src/loading_music_player.h
)

target_sources(bf3_godot PRIVATE
    src/game_fx.cpp
    src/fx_decals.cpp
    src/fx_decals.h
)

target_sources(bf3_godot PRIVATE
    src/death_camera.h
    src/tdm_flow.h
    src/m2b_check.h
    src/level_session_tdm.h
)

target_sources(bf3_godot PRIVATE
    src/death_camera.cpp
    src/eor_camera.cpp
    src/eor_camera.h
    src/eor_flash.cpp
    src/eor_flash.h
)

target_sources(bf3_godot PRIVATE
    src/overlay_screens.h
    src/overlay_screens.cpp
    src/vehicle_hud_screens.h
    src/vehicle_hud_screens.cpp
    src/hud_view_paint.h
    src/hud_view_paint.cpp
)

target_sources(bf3_godot PRIVATE
)

target_sources(bf3_godot PRIVATE
    src/level_session_tdm.cpp
    src/level_session_squad.cpp
    src/tdm_flow.cpp
    src/tdm_args.cpp
)

target_sources(bf3_godot PRIVATE
    src/level_session_menu.cpp
    src/level_session_menu.h
)

target_sources(bf3_godot PRIVATE
    src/native_options.cpp
    src/native_options.h
)

target_sources(bf3_godot PRIVATE
    src/iff_frame.h
    src/iff_frame.cpp
)

target_sources(bf3_godot PRIVATE
    src/game_settings.cpp
    src/game_settings.h
)

target_sources(bf3_godot PRIVATE
    src/ui_pages.cpp
    src/ui_post_process.cpp
    src/ui_post_process.h
    src/ui_cursor.cpp
    src/ui_cursor.h
    src/overview_map.cpp
    src/overview_map.h
    src/minimap_debug.h
)

target_sources(bf3_godot PRIVATE
    src/ui_stage.cpp
    src/ui_stage.h
)

if(OPENBF3_BUILD_CHECKS)
    target_sources(bf3_godot PRIVATE
        src/audio_demo.cpp
        src/audio_demo.h
        src/audio_ingame_check.cpp
        src/audio_ingame_check.h
        src/shake_check.cpp
        src/shake_check.h
        src/collision_check.cpp
        src/collision_check.h
        src/audio_areas_check.cpp
        src/audio_areas_check.h
        src/crosshair_walk_check.cpp
        src/tree_hits_check.cpp
        src/tree_hits_check.h
        src/net_overlay_check.cpp
        src/net_overlay_check.h
        src/squad_team_check.cpp
        src/squad_team_check.h
        src/fx3_demo.cpp
        src/fx3_demo.h
        src/fx_demo.cpp
        src/fx_demo.h
        src/fx_ref.cpp
        src/fx_ref.h
        src/hud_check.cpp
        src/hud_check.h
        src/m0_inspector_check.cpp
        src/m0_inspector_check.h
        src/m1_check.cpp
        src/m1_check.h
        src/m2a_check.cpp
        src/m2a_viewmodel_check.cpp
        src/m2a_viewmodel_demo.cpp
        src/m2a_viewmodel_demo.h
        src/m2b_check.cpp
        src/m2b_check_rows.cpp
        src/m2b_check_rows.h
        src/deploy_check.cpp
        src/deploy_check.h
        src/deploy_fire_check.cpp
        src/eor_check.cpp
        src/eor_check.h
        src/fov_round_check.cpp
        src/fov_round_check.h
        src/loading_screen_check.cpp
        src/loading_screen_check.h
        src/m9_reload_check.cpp
        src/m9_reload_check.h
        src/minimap_check.cpp
        src/minimap_check.h
        src/minimap_modes_check.cpp
        src/minimap_modes_check.h
        src/conquest_hud_check.cpp
        src/conquest_hud_check.h
        src/icons3d_check.cpp
        src/icons3d_check.h
        src/commo_rose_check.cpp
        src/commo_rose_check.h
        src/native_hud_exit_check.cpp
        src/native_hud_exit_check.h
        src/native_hud_moments.cpp
        src/native_screens_check.cpp
        src/native_screens_check.h
        src/overlay_check.cpp
        src/overlay_check.h
        src/s0_selftest.cpp
        src/s0_selftest.h
        src/swf_view_check.cpp
        src/swf_view_check.h
        src/tp_crowd_check.cpp
        src/tp_crowd_check.h
        src/ui_font_check.cpp
        src/ui_font_check.h
        src/ui_open_census_check.cpp
        src/ui_open_census_check.h
        src/viewmodel_demo.cpp
        src/viewmodel_demo.h
        src/widget_shots_check.cpp
        src/widget_shots_check.h
    )
    target_sources(bf3_godot PRIVATE
        src/ui_effects_check.cpp
        src/ui_effects_check.h
    )
    target_sources(bf3_godot PRIVATE
        src/settings_check.cpp
        src/settings_check.h
    )
    target_sources(bf3_godot PRIVATE
        src/late_join_check.cpp
        src/late_join_check.h
    )
    target_sources(bf3_godot PRIVATE
        src/look_rate_check.cpp
        src/look_rate_check.h
    )
    target_sources(bf3_godot PRIVATE
        src/viewmodel_projection_check.cpp
        src/viewmodel_projection_check.h
    )
    target_sources(bf3_godot PRIVATE
        src/menu_check.cpp
        src/menu_check.h
    )
    target_sources(bf3_godot PRIVATE
        src/menu_frames_check.cpp
        src/menu_frames_check.h
    )
    target_sources(bf3_godot PRIVATE
        src/options_check.cpp
        src/options_check.h
    )
    target_sources(bf3_godot PRIVATE
        src/ui_sizes_check.cpp
        src/ui_sizes_check.h
    )
    target_sources(bf3_godot PRIVATE
        src/gadgets_draw_check.cpp
        src/gadgets_draw_check.h
    )
    target_sources(bf3_godot PRIVATE
        src/smoke_sight_check.cpp
        src/smoke_sight_check.h
    )
    target_sources(bf3_godot PRIVATE
        src/minimap_vehicle_check.cpp
        src/minimap_vehicle_check.h
    )
    target_sources(bf3_godot PRIVATE
        src/vehicle_drive_check.cpp
        src/vehicle_drive_check.h
    )
    target_sources(bf3_godot PRIVATE
        src/fire_guard_check.cpp
        src/fire_guard_check.h
    )
    target_sources(bf3_godot PRIVATE
        src/vault_run_check.cpp
        src/vault_run_check.h
    )
    target_sources(bf3_godot PRIVATE
        src/water_run_check.cpp
        src/water_run_check.h
        src/ladder_run_check.cpp
        src/ladder_run_check.h
    )
    target_sources(bf3_godot PRIVATE
        src/bot_arrival_check.cpp
        src/bot_arrival_check.h
        src/bot_vehicles_check.cpp
        src/bot_vehicles_check.h
        src/ai_debug_check.cpp
        src/ai_debug_check.h
    )
    target_link_libraries(bf3_godot PRIVATE bf3_sim_harness)
    target_include_directories(bf3_godot PRIVATE ${PROJECT_SOURCE_DIR}/tests)
    target_include_directories(bf3_godot PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_sources(bf3_godot PRIVATE src/moments/in_round_moments.h)
    openbf3_registry(bf3_godot src/moments native_hud_moments.h NativeHudMomentGroups bf3::godot_side register_native_hud_moments_ register_native_hud_moment_files)
endif()
target_compile_definitions(bf3_godot PRIVATE OPENBF3_BUILD_CHECKS=$<BOOL:${OPENBF3_BUILD_CHECKS}>)
target_sources(bf3_godot PRIVATE
    src/video_memory.cpp
    src/video_memory.h
)
target_link_libraries(bf3_godot PRIVATE dxgi)
target_sources(bf3_godot PRIVATE
    src/net_overlay.cpp
    src/net_overlay.h
    src/ai_debug_view.cpp
    src/ai_debug_view.h
)
target_sources(bf3_godot PRIVATE
    src/fx_trace.cpp
    src/fx_trace.h
)
target_sources(bf3_godot PRIVATE
    src/upnp_mapping.cpp
    src/upnp_mapping.h
)
target_sources(bf3_godot PRIVATE
    src/logic_placements.cpp
    src/logic_placements.h
)

target_sources(bf3_godot PRIVATE
    src/tree_bridge.cpp
    src/tree_bridge.h
    src/tree_breaks.cpp
    src/tree_breaks.h
    src/tree_sources.cpp
    src/tree_sources.h
)
