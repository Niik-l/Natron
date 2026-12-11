#!/usr/bin/env bash
# Phase 06 — assemble the self-contained Natron.app and the tester DMG.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"; source "$HERE/config.sh"; source "$HERE/lib.sh"
require_macos; use_env

[ -d "$BUILD_DIR/App/Natron.app" ] || die "no $BUILD_DIR/App/Natron.app — run ./04-natron.sh first"

# OCIO configs are mandatory at runtime (the OFX IO plugin aborts without one).
# The bundler copies build-mac/Resources/OpenColorIO-Configs/<cfg>; "natron" is
# the only config shipped by default (--full-ocio adds aces_1.0.1, ~830 MB).
OCIO_ROOT="$BUILD_DIR/Resources/OpenColorIO-Configs"
if [ ! -d "$OCIO_ROOT/natron" ]; then
  log "fetching the OCIO configs ($OCIO_CONFIGS_TAG)"
  mkdir -p "$BUILD_DIR/Resources"
  curl -fL "https://github.com/NatronGitHub/OpenColorIO-Configs/archive/$OCIO_CONFIGS_TAG.tar.gz" \
    | tar xz -C "$BUILD_DIR/Resources"
  mv "$BUILD_DIR/Resources/OpenColorIO-Configs-$OCIO_CONFIGS_TAG" "$OCIO_ROOT"
fi

log "bundling (this copies ~150 dylibs and ad-hoc signs everything)"
python3 "$NATRON_DIR/tools/macos-bundle.py" \
  --build "$BUILD_DIR" --out "$DIST_DIR" --env "$CONDA_ENV" \
  --ofx "$OPENFX_IO_DIR/build/Plugins" \
  --ofx "$OPENFX_MISC_DIR/build"

[ -x "$DIST_DIR/Natron.app/Contents/MacOS/Natron" ] || die "bundled app is incomplete"
# The bundle must not depend on the conda env or on $HOME.
if otool -L "$DIST_DIR/Natron.app/Contents/MacOS/Natron" | grep -q "$CONDA_ENV"; then
  die "the executable still links against the conda env — bundler dylib collection failed"
fi

log "building the DMG"
sh "$NATRON_DIR/tools/macos-dmg.sh" "$DIST_DIR/Natron.app" "$DIST_DIR/Natron.dmg"

ok "Phase 06 (bundle) complete"
echo "  app: $DIST_DIR/Natron.app"
echo "  dmg: $DIST_DIR/Natron.dmg"
