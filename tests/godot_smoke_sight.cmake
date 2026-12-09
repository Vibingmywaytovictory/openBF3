cmake_minimum_required(VERSION 3.29)
set(GODOT_WINDOWED TRUE)
include(${CMAKE_CURRENT_LIST_DIR}/godot_common.cmake)
set(cache "${BUILD_DIR}/godot-cache/${ROW}")
set(shots "${BUILD_DIR}/shots/${ROW}")
file(MAKE_DIRECTORY "${cache}" "${shots}")
godot_run(SKIP_WITHOUT_INSTALL TIMEOUT 150
    ARGS --path "${PROJECT_DIR}" --resolution 1280x720 res://scenes/metro_tdm.tscn -- --bots=3 --deploy-screen=1 --preround=0 --min-players=1
        --smoke-sight "--smoke-sight-shot=${shots}/smoke_between.png" "--bf3-cache=${cache}")
godot_require_pass("SMOKE SIGHT: PASS")
godot_require_pass("\\[level\\] install unchanged: yes")
