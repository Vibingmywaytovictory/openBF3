cmake_minimum_required(VERSION 3.29)
set(GODOT_WINDOWED TRUE)
include(${CMAKE_CURRENT_LIST_DIR}/godot_common.cmake)
set(shots "$ENV{OPENBF3_FX3_SHOT_DIR}")
if(shots STREQUAL "")
    set(shots "${BUILD_DIR}/shots/godot.fx3_demo")
endif()
set(root "${BUILD_DIR}/godot-cache/godot.fx3_demo")
file(MAKE_DIRECTORY "${root}")
godot_run(SKIP_WITHOUT_INSTALL TIMEOUT 600
    ARGS --path "${PROJECT_DIR}" res://scenes/fx3_demo.tscn -- --fx3-check --walkers=0 --no-hud "--bf3-cache=${root}"
        "--fx3-shot-dir=${shots}" --quit-after=6000)
godot_require_pass("FX3 DEMO: PASS" "; shots in ${shots}")
# SOURCE: notes R17-EN-lm-decals D1 and TV1, checker-confirmed: a decal pixel's ambient is the decal's albedo x the
# target 3 of the wall under it, so the impacts on the shaded concrete stand out from the wall's own texture.
execute_process(COMMAND "${PYTHON}" "${CMAKE_CURRENT_LIST_DIR}/look_decal_contrast.py" "${shots}/fx3_decals_concrete.png"
    RESULT_VARIABLE contrast_rc OUTPUT_VARIABLE contrast_out ERROR_VARIABLE contrast_err)
message("${contrast_out}${contrast_err}")
if(NOT contrast_rc STREQUAL "0")
    message(FATAL_ERROR "${ROW}: the impact decals on the shaded concrete vary no more than the wall around them")
endif()
message("${ROW}: PASS; shots in ${shots}")
