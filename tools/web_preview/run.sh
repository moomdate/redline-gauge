#!/usr/bin/env bash
# Build the clickable browser preview. Needs emscripten (brew install emscripten).
set -euo pipefail
cd "$(dirname "$0")"
S=../../src
mkdir -p out
em++ -std=c++17 -O2 -I "$S" web.cpp "$S"/ui/{canvas,gauge_ui,gauge_model,settings_ui,splash_ui,theme,drag_timer,timer_ui,link_ui,dtc_ui,scan_ui}.cpp \
    "$S"/ui/v2/{data_wave_ui,race_code_ui}.cpp "$S/core/provenance.cpp" "$S"/data/{gauge_bus,sim_source}.cpp \
    -sSINGLE_FILE=1 -sALLOW_MEMORY_GROWTH=0 -sEXPORTED_RUNTIME_METHODS=HEAPU16 --shell-file shell.html -o out/redline.html
echo "wrote tools/web_preview/out/redline.html"
