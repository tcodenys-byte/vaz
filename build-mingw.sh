#!/usr/bin/env bash
# Cross-compile both parts from Linux with MinGW-w64.
# Needs: x86_64-w64-mingw32-g++ (posix threads), i686-w64-mingw32-g++, cmake.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
OUT="$ROOT/build"

cmake -S "$ROOT" -B "$OUT/host32" -DVAZB_PART=host32 -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_TOOLCHAIN_FILE="$ROOT/cmake/mingw-i686.cmake"
cmake --build "$OUT/host32" -j

cmake -S "$ROOT" -B "$OUT/plugin" -DVAZB_PART=plugin -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_TOOLCHAIN_FILE="$ROOT/cmake/mingw-x64.cmake" \
      -DVAZB_HOST32_EXE="$OUT/host32/VazBridge32.exe"
cmake --build "$OUT/plugin" -j

echo
echo "Bundle: $OUT/plugin/VST3/VazModular.vst3"
