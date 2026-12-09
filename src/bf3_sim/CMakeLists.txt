add_library(bf3_sim STATIC
    src/physics_world.cpp
    src/nav_link.cpp
    include/bf3/sim/physics_world.h
    include/bf3/sim/nav_link.h
)
target_include_directories(bf3_sim PUBLIC include)
target_link_libraries(bf3_sim PRIVATE Jolt Recast Detour)
openbf3_module(bf3_sim)

target_link_libraries(bf3_sim PUBLIC bf3_core)
target_sources(bf3_sim PRIVATE
    include/bf3/sim/sim_types.h
    include/bf3/sim/command.h
    include/bf3/sim/soldier_state.h
    include/bf3/sim/static_world.h
    include/bf3/sim/collision_world.h
    include/bf3/sim/soldier_motor.h
    include/bf3/sim/spawn.h
    src/collision_world_internal.h
)

target_sources(bf3_sim PRIVATE
    src/jolt_runtime.cpp
    src/jolt_runtime.h
    src/static_drops.cpp
    src/static_world.cpp
    src/static_world_internal.h
    src/static_world_cache.cpp
    src/static_world_terrain.cpp
    src/collision_world.cpp
)

target_sources(bf3_sim PRIVATE
    include/bf3/sim/prediction.h
    include/bf3/sim/vault.h
    src/soldier_state.cpp
    src/motor_tuning.cpp
    src/soldier_motor.cpp
    src/vault.cpp
    src/spawn.cpp
    src/prediction.cpp
    include/bf3/sim/water.h
    src/water.cpp
    src/soldier_water.h
    src/soldier_water.cpp
    include/bf3/sim/ladder.h
    include/bf3/sim/parachute.h
    src/ladder.cpp
    src/parachute.cpp
)

target_sources(bf3_sim PRIVATE
    src/logic/logic_runtime.cpp
    src/logic/logic_ghost.cpp
    src/logic/logic_native.cpp
    include/bf3/sim/logic/logic_runtime.h
    include/bf3/sim/logic/logic_native.h
)

target_sources(bf3_sim PRIVATE
    include/bf3/sim/nav.h
    include/bf3/sim/nav_query.h
    include/bf3/sim/bots/bot_stats.h
    include/bf3/sim/bots/walker_brain.h
    src/nav_internal.h
    src/nav.cpp
    src/nav_bake.cpp
    src/nav_cache.cpp
    src/nav_validate.cpp
    src/nav_components.cpp
    src/nav_graph.cpp
    src/nav_query.cpp
    src/bots/path_service.cpp
    src/bots/walker_brain.cpp
)
target_link_libraries(bf3_sim PRIVATE DetourCrowd)

target_sources(bf3_sim PRIVATE
    include/bf3/sim/vehicle_types.h
    include/bf3/sim/vehicle_ghost.h
    include/bf3/sim/vehicle_model.h
    include/bf3/sim/vehicle_world.h
    include/bf3/sim/ragdoll_world.h
    include/bf3/sim/tree_parts.h
    src/vehicle_types.cpp
    src/vehicle_ghost.cpp
    src/vehicle_tuning.cpp
    src/vehicle_model.cpp
    src/vehicle_world_internal.h
    src/vehicle_world.cpp
    src/ragdoll_world.cpp
    src/tree_parts.cpp
    include/bf3/sim/vehicles/land_rules.h
    include/bf3/sim/vehicles/vehicle_spawning.h
    include/bf3/sim/vehicles/vehicle_input.h
    src/vehicles/land_rules.cpp
    src/vehicles/land_model.h
    src/vehicles/land_model.cpp
    src/vehicles/land_drive.h
    src/vehicles/land_drive.cpp
    include/bf3/sim/vehicles/turret_rules.h
    include/bf3/sim/vehicles/tracked_rules.h
    include/bf3/sim/vehicles/vehicle_weapon_rules.h
    src/vehicles/turret_rules.cpp
    src/vehicles/tracked_rules.cpp
    include/bf3/sim/vehicles/chassis_mass.h
    src/vehicles/chassis_mass.cpp
    include/bf3/sim/vehicles/chassis_rules.h
    src/vehicles/chassis_rules.cpp
    include/bf3/sim/vehicles/tyre_rules.h
    src/vehicles/tyre_rules.cpp
    include/bf3/sim/vehicles/land_wheel.h
    src/vehicles/land_wheel.cpp
    src/vehicles/vehicle_weapon_rules.cpp
    include/bf3/sim/vehicles/vehicle_armament.h
    src/vehicles/vehicle_armament.cpp
    include/bf3/sim/vehicles/vehicle_damage.h
    src/vehicles/vehicle_damage.cpp
    include/bf3/sim/vehicles/vehicle_targets.h
    src/vehicles/vehicle_targets.cpp
    src/jolt_convert.h
    include/bf3/sim/vehicles/vehicle_obstacles.h
    src/vehicles/vehicle_obstacles_internal.h
    src/vehicles/vehicle_obstacles.cpp
    include/bf3/sim/vehicles/run_over_rules.h
    src/vehicles/run_over_rules.cpp
)

target_sources(bf3_sim PRIVATE
    include/bf3/sim/weapons/sim_time.h
    include/bf3/sim/weapons/weapon_input.h
    include/bf3/sim/weapons/weapon_rng.h
    include/bf3/sim/weapons/mechanics.h
    include/bf3/sim/weapons/hit_target.h
    include/bf3/sim/weapons/surface_materials.h
    include/bf3/sim/weapons/weapon_sim_def.h
    include/bf3/sim/weapons/spread_recoil.h
    include/bf3/sim/weapons/weapon_sim.h
    include/bf3/sim/weapons/damage.h
    include/bf3/sim/weapons/ballistics.h
    include/bf3/sim/weapons/range_lane.h
)
target_sources(bf3_sim PRIVATE
    src/weapons/weapons_internal.h
    src/weapons/weapon_sim_def.cpp
    src/weapons/surface_materials.cpp
    src/weapons/spread_recoil.cpp
    src/weapons/weapon_sim.cpp
    src/weapons/hit_target.cpp
    src/weapons/damage.cpp
    src/weapons/ballistics.cpp
    src/weapons/range_lane.cpp
    include/bf3/sim/weapons/weapon_install.h
    src/weapons/weapon_install.cpp
)

target_sources(bf3_sim PRIVATE
    include/bf3/sim/weapons/weapon_rules.h
    src/weapons/weapon_rules.cpp
    include/bf3/sim/weapons/mechanics_tuning.h
    include/bf3/sim/weapons/posed_target.h
)

target_sources(bf3_sim PRIVATE
    src/weapons/posed_target.cpp
)

target_sources(bf3_sim PRIVATE
    src/weapons/mechanics_tuning.cpp
)

target_sources(bf3_sim PRIVATE
    include/bf3/sim/logic/round_natives.h
    include/bf3/sim/bots/perception.h
)

target_sources(bf3_sim PRIVATE
    src/logic/round_natives.cpp
)

target_sources(bf3_sim PRIVATE
    src/bots/perception.cpp
)

target_sources(bf3_sim PRIVATE
    include/bf3/sim/logic/sound_area_natives.h
    src/logic/sound_area_natives.cpp
)

target_sources(bf3_sim PRIVATE
    include/bf3/sim/logic/ir_reverb_natives.h
    src/logic/ir_reverb_natives.cpp
)

target_sources(bf3_sim PRIVATE
    include/bf3/sim/logic/placement_drivers.h
    src/logic/placement_drivers.cpp
)

target_sources(bf3_sim PRIVATE
    include/bf3/sim/weapons/gadgets.h
    src/weapons/gadgets.cpp
    include/bf3/sim/weapons/locking.h
    src/weapons/locking.cpp
    include/bf3/sim/weapons/guidance.h
    src/weapons/guidance.cpp
)

target_sources(bf3_sim PRIVATE
    include/bf3/sim/weapons/suppression.h
    src/weapons/suppression.cpp
)

target_sources(bf3_sim PRIVATE
    include/bf3/sim/weapons/supported_shooting.h
    src/weapons/supported_shooting.cpp
)

target_sources(bf3_sim PRIVATE
    include/bf3/sim/weapons/scope_sway.h
    src/weapons/scope_sway.cpp
)

target_sources(bf3_sim PRIVATE
    include/bf3/sim/weapons/melee.h
    src/weapons/melee.cpp
)

target_sources(bf3_sim PRIVATE
    include/bf3/sim/spotting.h
    include/bf3/sim/commo.h
    src/spotting.cpp
    src/commo.cpp
)

target_sources(bf3_sim PRIVATE
    include/bf3/sim/logic/conquest_rules.h
    src/logic/conquest_rules.cpp
)

target_sources(bf3_sim PRIVATE
    include/bf3/sim/logic/conquest_data.h
    include/bf3/sim/logic/conquest_natives.h
    src/logic/conquest_data.cpp
    src/logic/conquest_natives.cpp
)

target_sources(bf3_sim PRIVATE
    include/bf3/sim/logic/under_fire.h
    src/logic/under_fire.cpp
)
