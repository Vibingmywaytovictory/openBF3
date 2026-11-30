cmake_minimum_required(VERSION 3.29)
set(GODOT_WINDOWED TRUE)
include(${CMAKE_CURRENT_LIST_DIR}/godot_common.cmake)
set(shots "${BUILD_DIR}/shots/${ROW}")
file(MAKE_DIRECTORY "${shots}")
file(REMOVE "${shots}/ai-debug.log")
godot_run(SKIP_WITHOUT_INSTALL TIMEOUT 420
    ARGS ${godot_log_args} --path "${PROJECT_DIR}" --resolution 1280x720 res://scenes/metro_tdm.tscn --
        --level=MP_007 --mode=ConquestSmall0 --bots=31 --deploy-screen=0 --preround=0 --min-players=1 --ai-debug
        "--ai-debug-log=${shots}/ai-debug.log" --ai-debug-check "--ai-debug-shots=${shots}" ${godot_cache_args})
foreach(r bot_driven_vehicle focus_key lines labels panel capture_drive lines_drawn capture_later vehicle_mesh
        capture_mesh toggle_key capture_hidden lines_hidden log)
    godot_require_pass("AI DEBUG ROW ${r} PASS")
endforeach()
godot_require_pass("AI DEBUG: PASS")
