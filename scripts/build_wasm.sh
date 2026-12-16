#!/usr/bin/env bash
# Builds the browser simulator: portable core + cpp/wasm/mmsim_wasm.cpp
#   -> site/src/sim/wasm/mmsim.mjs and mmsim.wasm (both committed, so the Pages workflow
#      needs no Emscripten).
# Usage (Git Bash, from anywhere): bash scripts/build_wasm.sh
#
# Emscripten is pinned to the version below. One-time setup, outside the repo:
#   git clone --depth 1 --branch 7.0.5 https://github.com/emscripten-core/emsdk.git ~/emsdk
#   EMSDK_PYTHON=<repo>/.venv/Scripts/python.exe
#   "$EMSDK_PYTHON" ~/emsdk/emsdk.py install 7.0.5 && "$EMSDK_PYTHON" ~/emsdk/emsdk.py activate 7.0.5
# Set EMSDK to use another location, and PYTHON if the repository has no .venv (a git worktree).
set -euo pipefail
VERSION=7.0.5
ROOT=$(cd "$(dirname "$0")/.." && pwd)
EMSDK=${EMSDK:-$HOME/emsdk}
EMPP_PY=$EMSDK/upstream/emscripten/em++.py
[ -f "$EMPP_PY" ] || { echo "Emscripten not found under $EMSDK (see the header of this script)" >&2; exit 1; }
PY=${PYTHON:-$ROOT/.venv/Scripts/python.exe}
[ -x "$PY" ] || PY=python3
export EM_CONFIG="$EMSDK/.emscripten"
command -v cygpath >/dev/null && EM_CONFIG=$(cygpath -m "$EM_CONFIG")
cd "$ROOT"
"$PY" "$EMPP_PY" --version | head -1 | grep -q " $VERSION " || { echo "expected Emscripten $VERSION" >&2; exit 1; }
OUT=site/src/sim/wasm
mkdir -p "$OUT"
"$PY" "$EMPP_PY" -std=c++20 -O3 -DNDEBUG -Wall -Wextra -Werror -fno-rtti -fno-exceptions -Icpp/include \
  cpp/wasm/mmsim_wasm.cpp cpp/src/backtest.cpp cpp/src/event_source.cpp cpp/src/exec_sim.cpp cpp/src/l3_synth.cpp \
  cpp/src/matching_engine.cpp cpp/src/strategy_as.cpp \
  --no-entry -sMODULARIZE -sEXPORT_ES6 -sENVIRONMENT=worker -sFILESYSTEM=0 -sALLOW_MEMORY_GROWTH \
  -sINCOMING_MODULE_JS_API=wasmBinary -sINITIAL_MEMORY=128MB -sMAXIMUM_MEMORY=1GB \
  -sEXPORTED_FUNCTIONS=_mm_alloc,_mm_free,_mm_error,_mm_names,_mm_load_slice,_mm_load_signal,_mm_run,_mm_data,_mm_size \
  -sEXPORTED_RUNTIME_METHODS=UTF8ToString,HEAPU8,HEAPF64 \
  -o "$OUT/mmsim.mjs"
ls -l "$OUT" | awk 'NR>1 {print $5, $NF}'
