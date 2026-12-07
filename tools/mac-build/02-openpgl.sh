#!/usr/bin/env bash
# Phase 02 — OpenPGL (Cycles path guiding).  Skipped with WITH_OPENPGL=0.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"; source "$HERE/config.sh"; source "$HERE/lib.sh"

if [ "${WITH_OPENPGL:-1}" != "1" ]; then ok "WITH_OPENPGL=0 — skipping OpenPGL"; exit 0; fi
require_macos; use_env

if [ ! -f "$OPENPGL_PREFIX/lib/libopenpgl.dylib" ]; then
  log "building OpenPGL $OPENPGL_VERSION"
  SRC="$NATRON_ROOT/openpgl"
  if [ -d "$SRC/.git" ]; then
    git -C "$SRC" fetch --depth 1 origin "$OPENPGL_VERSION"
    git -C "$SRC" checkout -q FETCH_HEAD
  else
    git clone --depth 1 -b "$OPENPGL_VERSION" https://github.com/RenderKit/openpgl.git "$SRC"
  fi
  cmake -S "$SRC" -B "$SRC/build" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$OPENPGL_PREFIX" \
    -DCMAKE_PREFIX_PATH="$CONDA_ENV" \
    -DCMAKE_OSX_DEPLOYMENT_TARGET="$DEPLOYMENT_TARGET" \
    -DOPENPGL_BUILD_PYTHON=OFF \
    -DOPENPGL_TBB_ROOT="$CONDA_ENV" \
    -DCMAKE_POLICY_VERSION_MINIMUM=3.5
  cmake --build "$SRC/build" -j"$(jobs_n)"
  cmake --install "$SRC/build"
else
  ok "OpenPGL already installed in $OPENPGL_PREFIX"
fi

# The dylib's install name is @rpath/libopenpgl.0.dylib.  Symlinking it into the
# env's lib/ puts it on the rpath Natron already has, and lets
# find_library(OPENPGL_LIB openpgl) succeed in App/CMakeLists.txt.
ln -sf "$OPENPGL_PREFIX"/lib/libopenpgl*.dylib "$CONDA_ENV/lib/"

ok "Phase 02 (OpenPGL) complete"
