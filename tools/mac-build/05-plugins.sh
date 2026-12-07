#!/usr/bin/env bash
# Phase 05 — OFX plugins: openfx-io (Read/Write/OIIO) and openfx-misc
# (Grade, Merge, Blur, ...).  On macOS the OFX scanner only looks inside
# .ofx.bundle/Contents/MacOS, which both projects' CMake already produces.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"; source "$HERE/config.sh"; source "$HERE/lib.sh"
require_macos; use_env

CMAKE_COMMON=(-G Ninja -DCMAKE_BUILD_TYPE=Release
  -DCMAKE_PREFIX_PATH="$CONDA_ENV"
  -DCMAKE_OSX_DEPLOYMENT_TARGET="$DEPLOYMENT_TARGET"
  -DBUILD_TESTING=OFF
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5)

log "openfx-misc: fetch CImg.h"
(cd "$OPENFX_MISC_DIR/CImg" && make CImg.h)

# OpenMP off: CImg includes omp.h, which is present in the env but not on the
# include path, and the plugin does not need it.
log "openfx-misc: configure + build"
cmake -S "$OPENFX_MISC_DIR" -B "$OPENFX_MISC_DIR/build" "${CMAKE_COMMON[@]}" \
  -DCMAKE_DISABLE_FIND_PACKAGE_OpenMP=TRUE
cmake --build "$OPENFX_MISC_DIR/build" -j"$(jobs_n)"

# Misc/CImg are SHARED targets, so the build leaves bare Misc.ofx / CImg.ofx at
# the top of the build dir.  macOS hosts only scan .ofx.bundle, and openfx-misc
# assembles the bundles (Info.plist + Resources/*.png) from its install() rules —
# install back into the build dir, which is the layout the bundler expects.
log "openfx-misc: install the .ofx.bundle layout"
cmake --install "$OPENFX_MISC_DIR/build" --prefix "$OPENFX_MISC_DIR/build"
for b in Misc CImg; do
  [ -f "$OPENFX_MISC_DIR/build/$b.ofx.bundle/Contents/MacOS/$b.ofx" ] \
    || die "openfx-misc incomplete ($b.ofx.bundle/Contents/MacOS/$b.ofx missing)"
done
ok "openfx-misc bundles installed (Misc.ofx, CImg.ofx)"

log "openfx-io: configure + build"
cmake -S "$OPENFX_IO_DIR" -B "$OPENFX_IO_DIR/build" "${CMAKE_COMMON[@]}"
cmake --build "$OPENFX_IO_DIR/build" -j"$(jobs_n)"
[ -d "$OPENFX_IO_DIR/build/Plugins/IO.ofx.bundle" ] || die "openfx-io incomplete (IO.ofx.bundle missing)"
ok "openfx-io built (IO.ofx)"

ok "Phase 05 (plugins) complete"
