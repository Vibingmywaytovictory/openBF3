cmake_minimum_required(VERSION 3.29)
set(GODOT_WINDOWED TRUE)
include(${CMAKE_CURRENT_LIST_DIR}/godot_common.cmake)
set(shots "${BUILD_DIR}/shots/${ROW}")
file(MAKE_DIRECTORY "${shots}")
godot_run(SKIP_WITHOUT_INSTALL TIMEOUT 420
    ARGS ${godot_log_args} --path "${PROJECT_DIR}" --resolution 1280x720 res://scenes/metro_tdm.tscn --
        --level=MP_007 --mode=ConquestLarge0 --bots=31 --deploy-screen=0 --preround=0 --min-players=1 --bot-arrival
        "--bot-arrival-shots=${shots}" ${godot_cache_args})
godot_require_pass("BOT ARRIVAL ROW tank_at_flag PASS")
godot_require_pass("BOT ARRIVAL ROW tank_crew_out PASS")
godot_require_pass("BOT ARRIVAL ROW jeep_at_flag PASS")
godot_require_pass("BOT ARRIVAL ROW jeep_crew_out PASS")
godot_require_pass("BOT ARRIVAL: PASS")