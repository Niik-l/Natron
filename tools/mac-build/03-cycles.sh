#!/usr/bin/env bash
# Phase 03 — Cycles standalone static libraries (skipped with WITH_CYCLES=0).
# Natron links these from App/CMakeLists.txt; the result is CPU-only on macOS.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"; source "$HERE/config.sh"; source "$HERE/lib.sh"

if [ "${WITH_CYCLES:-1}" != "1" ]; then ok "WITH_CYCLES=0 — skipping Cycles"; exit 0; fi
require_macos; use_env
[ -d "$CYCLES_DIR/.git" ] || die "no $CYCLES_DIR — run ./01-sources.sh first"
mkdir -p "$CYCLES_BUILD_DIR"; cd "$CYCLES_BUILD_DIR"

PY_LIB="$(ls "$CONDA_ENV"/lib/libpython3*.dylib 2>/dev/null | head -1)"
[ -n "$PY_LIB" ] || die "no libpython in $CONDA_ENV/lib"
PY_VER="$(basename "$PY_LIB" | sed -e 's/^libpython//' -e 's/\.dylib$//')"
TBB_LIB="$(ls "$CONDA_ENV"/lib/libtbb.[0-9]*.dylib 2>/dev/null | head -1)"
[ -n "$TBB_LIB" ] || die "no libtbb in $CONDA_ENV/lib"

GUIDING=OFF; GUIDING_ARGS=()
if [ "${WITH_OPENPGL:-1}" = "1" ]; then
  GUIDING=ON
  GUIDING_ARGS=(-Dopenpgl_DIR="$(ls -d "$OPENPGL_PREFIX"/lib/cmake/openpgl-* | head -1)")
fi

log "configuring Cycles (python $PY_VER, guiding $GUIDING)"
cmake "$CYCLES_DIR" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="$CONDA_ENV" \
  -DCMAKE_OSX_DEPLOYMENT_TARGET="$DEPLOYMENT_TARGET" \
  -DPYTHON_VERSION="$PY_VER" -DPYTHON_ROOT_DIR="$CONDA_ENV" \
  -DPYTHON_LIBRARY="$PY_LIB" -DPYTHON_LIBPATH="$CONDA_ENV/lib" \
  -DPYTHON_INCLUDE_DIR="$CONDA_ENV/include/python$PY_VER" \
  -DPYTHON_INCLUDE_CONFIG_DIR="$CONDA_ENV/include/python$PY_VER" \
  -DNANOVDB_ROOT_DIR="$CONDA_ENV" -DNANOVDB_INCLUDE_DIR="$CONDA_ENV/include" \
  -DTBB_ROOT_DIR="$CONDA_ENV" -DTBB_INCLUDE_DIR="$CONDA_ENV/include" -DTBB_LIBRARY="$TBB_LIB" \
  -DWITH_CYCLES_STANDALONE=ON -DWITH_CYCLES_STANDALONE_GUI=OFF \
  -DWITH_CYCLES_USD=OFF -DWITH_CYCLES_HYDRA_RENDER_DELEGATE=OFF \
  -DWITH_CYCLES_OSL=OFF \
  -DWITH_CYCLES_DEVICE_CUDA=OFF -DWITH_CYCLES_DEVICE_OPTIX=OFF \
  -DWITH_CYCLES_DEVICE_HIP=OFF -DWITH_CYCLES_DEVICE_ONEAPI=OFF \
  -DWITH_CYCLES_DEVICE_METAL=OFF \
  -DWITH_CYCLES_EMBREE=ON -DWITH_CYCLES_OPENIMAGEDENOISE=ON \
  -DWITH_CYCLES_OPENCOLORIO=ON -DWITH_CYCLES_OPENSUBDIV=ON \
  -DWITH_CYCLES_OPENVDB=ON -DWITH_CYCLES_ALEMBIC=OFF \
  -DWITH_CYCLES_PATH_GUIDING="$GUIDING" "${GUIDING_ARGS[@]}" \
  -DWITH_CYCLES_LOGGING=OFF -DWITH_LIBS_PRECOMPILED=OFF

log "building Cycles (-j$(jobs_n)) — this is the long phase"
cmake --build . -j"$(jobs_n)"

[ -f lib/libcycles_subd.a ] || die "Cycles build incomplete (lib/libcycles_subd.a missing)"
ok "Cycles @ $(git -C "$CYCLES_DIR" rev-parse --short HEAD)"
ok "Phase 03 (Cycles) complete"
