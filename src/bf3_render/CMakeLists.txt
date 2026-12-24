add_library(bf3_render STATIC
    src/mesh_prep.cpp
    src/texture_prep.cpp
    src/material_lookup.cpp
    src/viewmodel_assets.cpp
    include/bf3/render/mesh_prep.h
    include/bf3/render/texture_prep.h
    include/bf3/render/material_lookup.h
    include/bf3/render/viewmodel_assets.h
)
target_include_directories(bf3_render PUBLIC include)
target_link_libraries(bf3_render PUBLIC bf3_core bf3_anim)
openbf3_module(bf3_render)
target_sources(bf3_render PRIVATE
    src/collision_prep.cpp
    include/bf3/render/collision_prep.h
)

target_sources(bf3_render PRIVATE
    src/mesh_cache.cpp
    src/level_prepare.cpp
    include/bf3/render/mesh_cache.h
    include/bf3/render/level_prepare.h
)

target_sources(bf3_render PRIVATE
    include/bf3/render/level_scene.h
)

target_sources(bf3_render PRIVATE
    src/placed_decals.cpp
    include/bf3/render/placed_decals.h
)

target_sources(bf3_render PRIVATE
    src/level_scene.cpp
    src/level_scene_internal.h
    src/scene_lanes.cpp
)

target_sources(bf3_render PRIVATE
    include/bf3/render/soldier_assets.h
    src/soldier_assets.cpp
)

target_sources(bf3_render PRIVATE
    src/shader_database.cpp
    src/look_materials.cpp
    src/look_environment.cpp
    src/look_exposure.cpp
    src/look_ao.cpp
    src/look_bloom.cpp
    src/screen_effect.cpp
    include/bf3/render/shader_database.h
    include/bf3/render/look_materials.h
    include/bf3/render/look_environment.h
    include/bf3/render/look_exposure.h
    include/bf3/render/look_ao.h
    include/bf3/render/look_bloom.h
    include/bf3/render/screen_effect.h
)

target_sources(bf3_render PRIVATE
    include/bf3/render/viewmodel_set.h
)

target_sources(bf3_render PRIVATE
    src/viewmodel_set.cpp
    src/detail_mesh.cpp
    src/weapon_detail.cpp
    src/weapon_holes.cpp
    src/weapon_rails.cpp
)

target_sources(bf3_render PRIVATE
    include/bf3/render/crowd_weapons.h
)

target_sources(bf3_render PRIVATE
    src/crowd_weapons.cpp
)

target_sources(bf3_render PRIVATE
    include/bf3/render/weapon_sockets.h
    src/weapon_sockets.cpp
)

target_sources(bf3_render PRIVATE
    include/bf3/render/weapon_camo.h
    src/weapon_camo.cpp
)

target_sources(bf3_render PRIVATE
    include/bf3/render/weapon_lights.h
    src/weapon_lights.cpp
)

target_sources(bf3_render PRIVATE
    include/bf3/render/level_lights.h
    src/level_lights.cpp
)

target_sources(bf3_render PRIVATE
    include/bf3/render/deployed_gadgets.h
    src/deployed_gadgets.cpp
    include/bf3/render/effect_meshes.h
    src/effect_meshes.cpp
    include/bf3/render/slot_textures.h
    src/slot_textures.cpp
    include/bf3/render/vehicle_meshes.h
    src/vehicle_meshes.cpp
)

target_sources(bf3_render PRIVATE
    include/bf3/render/dxbc.h
    include/bf3/render/program_database.h
    src/program_database.cpp
    include/bf3/render/light_pass.h
    src/light_pass.cpp
    include/bf3/render/light_probe.h
    src/light_probe.cpp
    include/bf3/render/object_probe.h
    src/object_probe.cpp
    include/bf3/render/probe_slots.h
    src/probe_slots.cpp
    include/bf3/render/character_light.h
    src/character_light.cpp
    include/bf3/render/emitter_light.h
    src/emitter_light.cpp
    include/bf3/render/surface_light.h
    src/surface_light.cpp
    include/bf3/render/sky_visibility.h
    src/sky_visibility.cpp
    include/bf3/render/edge_light_map.h
    src/edge_light_map.cpp
    include/bf3/render/edge_models.h
    src/edge_models.cpp
    include/bf3/render/look_shader.h
    src/look_shader.cpp
    include/bf3/render/shader_translate.h
    include/bf3/render/terrain_look.h
    include/bf3/render/terrain_scatter.h
    src/dxbc.cpp
    src/shader_translate.cpp
    src/terrain_look.cpp
    src/terrain_scatter.cpp
    src/terrain_scatter_program.cpp
    include/bf3/render/roads.h
    src/roads.cpp
    include/bf3/render/terrain_program.h
    src/terrain_program.cpp
    include/bf3/render/terrain_detail.h
    src/terrain_detail.cpp
    include/bf3/render/terrain_page.h
    src/terrain_page.cpp
    include/bf3/render/water.h
    src/water.cpp
    include/bf3/render/surface_decals.h
    src/surface_decals.cpp
)

target_sources(bf3_render PRIVATE
    include/bf3/render/viewmodel_vault.h
    src/viewmodel_vault.cpp
)

target_sources(bf3_render PRIVATE
    include/bf3/render/tree_wind.h
    src/tree_wind.cpp
    include/bf3/render/tree_skin.h
    src/tree_skin.cpp
    include/bf3/render/view_cull.h
    src/view_cull.cpp
)
