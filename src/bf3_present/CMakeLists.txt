add_library(bf3_present STATIC
    src/presentation_events.cpp
    src/effect_seed.cpp
    src/hit_reactions.cpp
    src/vehicle_damage_fx.cpp
    src/vehicle_parts.cpp
    src/vehicle_zoom.cpp
    src/vehicle_turrets.cpp
    src/vehicle_wheels.cpp
    src/turn_about.h
    include/bf3/present/presentation_events.h
    include/bf3/present/presented.h
    include/bf3/present/hit_reactions.h
    include/bf3/present/effect_seed.h
    include/bf3/present/vehicle_damage_fx.h
    include/bf3/present/vehicle_parts.h
    include/bf3/present/vehicle_zoom.h
    include/bf3/present/vehicle_turrets.h
    include/bf3/present/vehicle_wheels.h
)
target_include_directories(bf3_present PUBLIC include)
target_link_libraries(bf3_present PUBLIC bf3_sim)
openbf3_module(bf3_present)
