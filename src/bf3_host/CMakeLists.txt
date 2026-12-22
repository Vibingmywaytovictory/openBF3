add_library(bf3_host STATIC
    src/server_host.cpp
    src/loopback_client.cpp
    src/tick_timer.cpp
    src/tick_timer.h
    src/steady_tick_clock.cpp
    include/bf3/host/tick_clock.h
    include/bf3/host/server_host.h
    include/bf3/host/loopback_client.h
)
target_include_directories(bf3_host PUBLIC include)
target_link_libraries(bf3_host PUBLIC bf3_present bf3_sim bf3_net bf3_core bf3_ai)
openbf3_module(bf3_host)

target_sources(bf3_host PRIVATE
    include/bf3/host/level_load.h
    include/bf3/host/game_server.h
    include/bf3/host/client_session.h
)

target_sources(bf3_host PRIVATE
    src/level_load.cpp
    src/game_server.cpp
    src/server_combat.cpp
    src/server_combat.h
    src/server_combat_log.cpp
    src/server_combat_log.h
    src/server_commands.cpp
    src/server_commands.h
    src/server_dev.cpp
    src/server_dev.h
    src/server_match.cpp
    src/server_match.h
    src/server_outbox.h
    src/server_slot_view.cpp
    src/server_slot_view.h
    src/server_slots.h
    src/server_soldiers.h
    src/server_snapshots.cpp
    src/server_snapshots.h
    src/server_spawner.cpp
    src/server_spawner.h
    src/server_conquest.cpp
    src/server_conquest.h
    src/conquest_wire.cpp
    include/bf3/host/conquest_wire.h
    src/server_spotting.cpp
    src/server_spotting.h
    src/server_trees.h
    src/server_trees.cpp
    src/client_trees.h
    src/client_trees.cpp
    include/bf3/host/level_vehicles.h
    src/vehicles/level_vehicles.cpp
    src/vehicles/server_vehicles.h
    src/vehicles/server_vehicles.cpp
    src/vehicles/vehicle_entry.h
    src/vehicles/vehicle_entry.cpp
    src/vehicles/vehicle_gunnery.h
    src/vehicles/vehicle_gunnery.cpp
    src/vehicles/vehicle_hits.h
    src/vehicles/vehicle_hits.cpp
    src/vehicles/vehicle_scope.h
    src/vehicles/vehicle_scope.cpp
    src/vehicles/bot_crew.h
    src/vehicles/bot_crew.cpp
    src/vehicles/bot_driver.h
    src/vehicles/bot_vehicle_plan.h
    src/vehicles/bot_driver.cpp
    src/vehicles/bot_vehicle_plan.cpp
    src/vehicles/bot_gunner.h
    src/vehicles/bot_gunner.cpp
    src/vehicles/vehicle_nav.h
    src/vehicles/vehicle_nav.cpp
    include/bf3/host/presented_vehicle.h
    src/vehicles/client_vehicles.h
    src/vehicles/client_vehicles.cpp
    src/vehicles/client_vehicle_prediction.h
    src/vehicles/client_vehicle_prediction.cpp
    src/spotter.cpp
    include/bf3/host/spotter.h
    src/client_session.cpp
    src/client_loop.cpp
    src/client_loop.h
    src/client_ticks.h
    src/client_transport.h
    src/client_transport.cpp
    src/client_prediction.cpp
    src/client_prediction.h
    src/client_input.cpp
    src/client_input.h
    src/client_gunplay.cpp
    src/client_gunplay.h
    src/client_match.cpp
    src/client_match.h
    src/client_events.cpp
    src/client_events.h
    src/client_tracks.cpp
    src/client_tracks.h
    src/client_clock.cpp
    src/client_clock.h
    src/client_link.cpp
    src/client_link.h
    src/rest_check.cpp
    include/bf3/host/rest_check.h
)
target_link_libraries(bf3_host PRIVATE psapi)

target_sources(bf3_host PRIVATE
    include/bf3/host/bot_fill.h
    include/bf3/host/bot_fill_stats.h
    include/bf3/host/server_tree_stats.h
    include/bf3/host/scale_bench.h
    src/bot_director.h
    src/bot_fill.cpp
    src/scale_bench.cpp
)

target_sources(bf3_host PRIVATE
    include/bf3/host/gunplay.h
    include/bf3/host/kits.h
    include/bf3/host/loadout.h
    include/bf3/host/target_bots.h
    include/bf3/host/server_view.h
    include/bf3/host/lag_comp.h
    include/bf3/host/presentation_events.h
    include/bf3/host/presentation_weapon.h
    include/bf3/host/client_projectiles.h
    include/bf3/host/downed_mates.h
    include/bf3/host/hud_feed.h
)

target_sources(bf3_host PRIVATE
    src/lag_comp.cpp
)

target_sources(bf3_host PRIVATE
    src/presentation_weapon.cpp
    src/client_projectiles.cpp
)

target_sources(bf3_host PRIVATE
    src/kits.cpp
    src/loadout.cpp
    src/target_bots.cpp
    src/gunplay.cpp
    src/server_melee.cpp
    src/server_melee.h
)
target_link_libraries(bf3_host PUBLIC bf3_anim)

target_sources(bf3_host PRIVATE
    src/downed_mates.cpp
    src/hud_feed.cpp
)

target_sources(bf3_host PRIVATE
    include/bf3/host/firefight_brain.h
    src/firefight_brain.cpp
    include/bf3/host/client_wiring.h
    src/client_wiring.cpp
)

target_sources(bf3_host PRIVATE
    include/bf3/host/firefight_run.h
    src/firefight_run.cpp
)

target_sources(bf3_host PRIVATE
    include/bf3/host/tdm_rules.h
    include/bf3/host/tdm_brain.h
    src/tdm_brain.cpp
    src/tdm_bot_awareness.cpp
    src/tdm_bot_awareness.h
    src/tdm_bot_common.h
    src/tdm_bot_movement.cpp
    src/tdm_bot_movement.h
    src/tdm_bot_objectives.cpp
    src/tdm_bot_support.cpp
    src/tdm_bot_objectives.h
    src/tdm_bot_shared.cpp
    src/tdm_bot_shared.h
    src/tdm_bot_targeting.cpp
    src/tdm_bot_targeting.h
    src/tdm_bot_weapons.cpp
    src/tdm_bot_weapons_vehicles.cpp
    src/tdm_bot_weapons.h
)

target_sources(bf3_host PRIVATE
    src/tdm_rules.cpp
)

target_sources(bf3_host PRIVATE
    src/hud_feed_tdm.cpp
    src/hud_feed_tdm_parts.h
    src/hud_feed_scoreboard.cpp
    src/hud_feed_kill_card.cpp
    src/hud_feed_spawn.cpp
    src/hud_feed_conquest.cpp
    src/hud_feed_round_end.cpp
    src/hud_feed_loadout.cpp
    src/hud_feed_menu.cpp
    src/hud_feed_squad.cpp
    src/hud_feed_vehicle.cpp
    src/vehicle_minimap.cpp
    include/bf3/host/round_stats.h
    src/round_stats.cpp
)

target_sources(bf3_host PRIVATE
    include/bf3/host/ui_flow_session.h
    src/ui_flow_session.cpp
    include/bf3/host/vehicle_hud_flow.h
    src/vehicle_hud_flow.cpp
    include/bf3/host/logic_screen_effects.h
    src/logic_screen_effects.cpp
    include/bf3/host/logic_effect_feed.h
    src/logic_effect_feed.cpp
    include/bf3/host/sound_state_feed.h
    src/sound_state_feed.cpp
    include/bf3/host/message_entity_feed.h
    src/message_entity_feed.cpp
)

target_sources(bf3_host PRIVATE
    include/bf3/host/sound_entity_logic.h
    src/sound_entity_logic.cpp
    include/bf3/host/voice_over_logic.h
    src/voice_over_logic.cpp
    include/bf3/host/logic_audio.h
    src/logic_audio.cpp
)

target_sources(bf3_host PRIVATE
    include/bf3/host/server_level.h
    src/server_level.cpp
    include/bf3/host/map_list.h
    src/map_list.cpp
    include/bf3/host/server_session.h
    src/server_session.cpp
    include/bf3/host/stuck_bots.h
    src/stuck_bots.cpp
    src/server_net_thread.cpp
    src/server_net_thread.h
)

target_sources(bf3_host PRIVATE
    src/server_handshake.cpp
    src/server_handshake.h
)

target_sources(bf3_host PRIVATE
    src/client_handshake.cpp
    src/client_handshake.h
)

target_sources(bf3_host PRIVATE
    include/bf3/host/load_bots.h
    src/load_bots.cpp
)

target_sources(bf3_host PRIVATE
    src/server_logic_sync.cpp
    src/server_logic_sync.h
    src/client_logic_sync.cpp
    src/client_logic_sync.h
)

target_sources(bf3_host PRIVATE
    include/bf3/host/squads.h
    src/squads.cpp
)

target_sources(bf3_host PRIVATE
    src/strategic_map.h
    src/strategic_map.cpp
    include/bf3/host/ai_world.h
    src/ai_world.h
    src/bot_control_info.h
    src/ai_world.cpp
    src/ai_pattern_hooks.h
    src/ai_pattern_hooks.cpp
    include/bf3/host/ai_level_config.h
    src/ai_level_config.cpp
    src/bot_weapon_templates.h
    src/bot_weapon_templates.cpp
    src/bot_weapon_relations.h
    src/bot_weapon_relations.cpp
    src/bot_strategic_strengths.h
    src/bot_strategic_strengths.cpp
    src/tdm_strategy.h
    src/tdm_strategy.cpp
    src/squad_focus_orders.h
    src/squad_focus_orders.cpp
    src/server_ghosts.h
    src/server_ghosts.cpp
    src/server_seats.cpp
    src/server_seats.h
    include/bf3/host/rotation.h
    src/rotation.cpp
)

target_sources(bf3_host PRIVATE
    src/tdm_bot_body.h
    src/tdm_bot_body.cpp
    include/bf3/host/ai_bot_source.h
    src/ai_bot_source.cpp
    include/bf3/host/ai_debug.h
    src/ai_debug.cpp
)

target_sources(bf3_host PRIVATE
    src/client_prepare.cpp
)

target_sources(bf3_host PRIVATE
    include/bf3/host/net_stats.h
    src/net_stats.cpp
)

target_sources(bf3_host PRIVATE
    include/bf3/host/own_hits.h
    src/own_hits.cpp
)

target_sources(bf3_host PRIVATE
    include/bf3/host/duel.h
    src/duel.cpp
)

target_sources(bf3_host PRIVATE
    include/bf3/host/squad_join.h
    src/squad_join.cpp
)

target_sources(bf3_host PRIVATE
    include/bf3/host/prediction_tally.h
    src/prediction_tally.cpp
)

target_sources(bf3_host PRIVATE
    include/bf3/host/gadgets.h
    src/server_gadgets.h
    src/server_gadgets.cpp
    src/server_gadgets_locks.cpp
)

target_sources(bf3_host PRIVATE
    include/bf3/host/spawn_effects.h
    src/spawn_effects.cpp
)
