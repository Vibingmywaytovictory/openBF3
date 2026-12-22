add_library(bf3_client_audio STATIC
    src/game_audio_frame.cpp
    src/kit_audio.cpp
    src/sound_fate_ledger.cpp
    src/area_feed.cpp
    src/area_wave_observer.cpp
    include/bf3/client_audio/game_audio_frame.h
    include/bf3/client_audio/kit_audio.h
    include/bf3/client_audio/sound_fate_ledger.h
    include/bf3/client_audio/area_feed.h
    include/bf3/client_audio/area_wave_observer.h
)
target_include_directories(bf3_client_audio PUBLIC include)
target_link_libraries(bf3_client_audio PUBLIC bf3_audio bf3_host)
openbf3_module(bf3_client_audio)

target_sources(bf3_client_audio PRIVATE
    src/area_beds.cpp
    include/bf3/client_audio/area_beds.h
)

target_sources(bf3_client_audio PRIVATE
    src/soldier_audio.cpp
    include/bf3/client_audio/soldier_audio.h
)

target_sources(bf3_client_audio PRIVATE
    src/vehicle_sounds.cpp
    include/bf3/client_audio/vehicle_sounds.h
)

target_sources(bf3_client_audio PRIVATE
    src/sound_state_audio.cpp
    include/bf3/client_audio/sound_state_audio.h
)

target_sources(bf3_client_audio PRIVATE
    src/vehicle_trigger_sounds.cpp
    include/bf3/client_audio/vehicle_trigger_sounds.h
)

target_sources(bf3_client_audio PRIVATE
    src/local_sound_states.cpp
    include/bf3/client_audio/local_sound_states.h
)

target_sources(bf3_client_audio PRIVATE
    src/loading_music.cpp
    include/bf3/client_audio/loading_music.h
)

target_sources(bf3_client_audio PRIVATE
    src/logic_sound_audio.cpp
    include/bf3/client_audio/logic_sound_audio.h
)
