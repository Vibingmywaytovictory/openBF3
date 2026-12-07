cmake_minimum_required(VERSION 3.29)
set(GODOT_WINDOWED TRUE)
include(${CMAKE_CURRENT_LIST_DIR}/godot_common.cmake)
if(LEVEL STREQUAL "MP_Subway")
    set(points "-167.966,64.625,-465.812,0,2,shellcasings_762_indoor_wave|-280.845,60.062,-567.190,0,1,shellcasings_762_outdoor_tarmac|-232.100,64.400,-484.950,0,0,shellcasings_762_outdoor_wave|-212.340,64.750,-479.360,0,6,shellcasings_762_indoor_wave")
elseif(LEVEL STREQUAL "MP_011")
    set(points "39.100,1.250,-49.670,0,6,shellcasings_762_indoor_wave|159.301,5.120,-115.258,0,0,shellcasings_762_outdoor_wave|-15.000,1.270,81.000,0,3,shellcasings_762_outdoor_tarmac")
else()
    message(FATAL_ERROR "godot.audio_areas: no points for ${LEVEL}")
endif()
set(cache "${BUILD_DIR}/godot-cache/${ROW}")
file(MAKE_DIRECTORY "${cache}")
godot_run(SKIP_WITHOUT_INSTALL TIMEOUT 115 HEADER "${LEVEL} TeamDeathMatch0"
    ARGS --path "${PROJECT_DIR}" res://scenes/metro_tdm.tscn -- "--level=${LEVEL}" --mode=TeamDeathMatch0 --audio-areas-check
        "--audio-areas-points=${points}" --bots=0 --deploy-screen=0 --preround=0 --min-players=1 "--bf3-cache=${cache}")
godot_require_pass("AUDIO AREAS: PASS")
godot_require_pass("\\[level\\] install unchanged: yes")
if(LEVEL STREQUAL "MP_Subway")
    # SOURCE: notes R13-SS-loading Rule 1 and 5 (MP_Subway's LoadingMusicPath is MP15's config, started while the level
    # loads and stopped once it is in).
    godot_require_pass("\\[audio\\] loading music: sound/levels/mp15/music/mp15_music_loading_01_patchconfig started")
    godot_require_pass("\\[audio\\] loading music: sound/levels/mp15/music/mp15_music_loading_01_patchconfig stopped")
endif()
