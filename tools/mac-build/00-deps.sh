#!/usr/bin/env bash
# Phase 00 — the conda environment, plus the two things conda does not give us:
# C++ Alembic (conda's "alembic" is the Python migration tool) and the flat
# Imath header layout that Alembic's includes expect.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"; source "$HERE/config.sh"; source "$HERE/lib.sh"
require_macos

[ -d "$MINIFORGE" ] || die "Miniforge3 not found at $MINIFORGE — install it (conda-forge) or set MINIFORGE=/path/to/miniforge3"
export PATH="$MINIFORGE/bin:$PATH"

if [ ! -x "$CONDA_ENV/bin/python" ]; then
  log "creating conda env '$CONDA_ENV_NAME' from environment-macos.yml"
  conda env create -f "$HERE/environment-macos.yml" || die "conda env create failed"
else
  ok "conda env '$CONDA_ENV_NAME' already exists"
fi
use_env
log "python: $("$CONDA_ENV/bin/python" -V 2>&1)"
"$CONDA_ENV/bin/python" -c "import PySide6, sys; print('PySide6', PySide6.__version__)" || die "PySide6 missing from the env"

# --- C++ Alembic -------------------------------------------------------
# The fork's Alembic-off code paths are extensively broken (ReadGeo,
# ReadAlembicArchive), so build the library into the env.  1.8.8 is the
# version the Windows build pins.
if [ ! -f "$CONDA_ENV/lib/libAlembic.dylib" ]; then
  log "building Alembic $ALEMBIC_VERSION"
  SRC="$NATRON_ROOT/alembic-$ALEMBIC_VERSION"
  if [ ! -d "$SRC" ]; then
    curl -fL "https://github.com/alembic/alembic/archive/refs/tags/$ALEMBIC_VERSION.tar.gz" \
      | tar xz -C "$NATRON_ROOT"
  fi
  cmake -S "$SRC" -B "$SRC/build" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_PREFIX_PATH="$CONDA_ENV" \
    -DCMAKE_INSTALL_PREFIX="$CONDA_ENV" \
    -DCMAKE_OSX_DEPLOYMENT_TARGET="$DEPLOYMENT_TARGET" \
    -DALEMBIC_SHARED_LIBS=ON -DUSE_HDF5=OFF -DALEMBIC_PYALEMBIC_ENABLE=OFF
  cmake --build "$SRC/build" -j"$(jobs_n)"
  cmake --install "$SRC/build"
else
  ok "Alembic already installed in the env"
fi
[ -f "$CONDA_ENV/lib/libAlembic.dylib" ] || die "Alembic build did not produce libAlembic.dylib"

# --- flat Imath headers -------------------------------------------------
# Alembic 1.8 includes <half.h>, <ImathMatrix.h>; conda ships Imath/*.h only.
log "linking the Imath headers into $CONDA_ENV/include"
for h in "$CONDA_ENV"/include/Imath/*.h; do
  ln -sf "Imath/$(basename "$h")" "$CONDA_ENV/include/$(basename "$h")"
done

ok "Phase 00 (deps) complete"
