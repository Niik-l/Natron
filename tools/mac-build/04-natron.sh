#!/usr/bin/env bash
# Phase 04 — configure + build Natron.app and NatronRenderer.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"; source "$HERE/config.sh"; source "$HERE/lib.sh"
require_macos; use_env

mkdir -p "$BUILD_DIR"; cd "$BUILD_DIR"

# Turning Cycles on in a build dir that was configured without it leaves a stale
# AUTOMOC cache: the newly globbed Engine/Dev/Cycles/*.cpp then fail on missing
# moc_CyclesRender*.cpp.  Clear it instead of debugging that.
if [ "${WITH_CYCLES:-1}" = "1" ] && [ -f CMakeCache.txt ] && ! grep -q 'NATRON_CYCLES:BOOL=ON' CMakeCache.txt; then
  warn "Cycles was off in this build dir — clearing the AUTOMOC cache"
  rm -rf Engine/NatronEngine_autogen Engine/CMakeFiles/NatronEngine_autogen.dir
fi

EXTRA=(-DNATRON_CYCLES="$WITH_CYCLES")
if [ "${WITH_CYCLES:-1}" = "1" ]; then
  EXTRA+=(-DNATRON_CYCLES_DIR="$CYCLES_DIR" -DNATRON_CYCLES_BUILD_DIR="$CYCLES_BUILD_DIR")
fi
if [ "${WITH_FASTVOLUME:-1}" = "1" ]; then
  EXTRA+=(-DNATRON_FASTVOLUME=ON -DNATRON_WGPU_DIR="$WGPU_DIR")
fi

log "configuring Natron"
cmake "$NATRON_DIR" -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_PREFIX_PATH="$CONDA_ENV" \
  -DCMAKE_OSX_DEPLOYMENT_TARGET="$DEPLOYMENT_TARGET" \
  -DCMAKE_C_COMPILER="$(xcrun --find clang)" \
  -DCMAKE_CXX_COMPILER="$(xcrun --find clang++)" \
  -DNATRON_QT6=ON -DNATRON_BUILD_TESTS=OFF -DNATRON_SYSTEM_LIBS=OFF \
  -DPython3_EXECUTABLE="$CONDA_ENV/bin/python" -DPython_EXECUTABLE="$CONDA_ENV/bin/python" \
  -DPython3_ROOT_DIR="$CONDA_ENV" -DPython_ROOT_DIR="$CONDA_ENV" \
  "${EXTRA[@]}"

log "building Natron (-j$(natron_jobs_n))"
cmake --build . -j"$(natron_jobs_n)"

[ -x "$BUILD_DIR/App/Natron.app/Contents/MacOS/Natron" ] || die "Natron binary missing"
[ -x "$BUILD_DIR/Renderer/NatronRenderer" ] || die "NatronRenderer binary missing"
ok "Phase 04 (Natron) complete"
