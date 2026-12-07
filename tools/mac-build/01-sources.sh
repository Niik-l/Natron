#!/usr/bin/env bash
# Phase 01 — fetch the pinned sources: Cycles, the two OFX bundles, wgpu-native.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"; source "$HERE/config.sh"; source "$HERE/lib.sh"
require_macos
mkdir -p "$NATRON_ROOT"

clone_at "$CYCLES_REPO"      "$CYCLES_REF"      "$CYCLES_DIR"
clone_at "$OPENFX_MISC_REPO" "$OPENFX_MISC_REF" "$OPENFX_MISC_DIR"
clone_at "$OPENFX_IO_REPO"   "$OPENFX_IO_REF"   "$OPENFX_IO_DIR"

# openfx-* need their Support / CImg submodules before cmake.
for d in "$OPENFX_MISC_DIR" "$OPENFX_IO_DIR"; do
  log "submodules: $(basename "$d")"
  git -C "$d" submodule update --init --recursive --depth 1
done

# wgpu-native v27 — SplatRender, FastVolumeRender and the LensDefocus GPU
# scatter link the release dylib.  The zip unpacks with webgpu.h/wgpu.h at the
# top and lib/libwgpu_native.dylib, which is what Engine/CMakeLists expects.
if [ ! -f "$WGPU_DIR/lib/libwgpu_native.dylib" ]; then
  case "$(uname -m)" in
    x86_64)  ASSET="wgpu-macos-x86_64-release.zip" ;;
    arm64)   ASSET="wgpu-macos-aarch64-release.zip" ;;
    *)       die "unsupported arch $(uname -m)" ;;
  esac
  log "wgpu-native $WGPU_VERSION ($ASSET)"
  mkdir -p "$WGPU_DIR"
  curl -fL "https://github.com/gfx-rs/wgpu-native/releases/download/$WGPU_VERSION/$ASSET" \
    -o "$WGPU_DIR/$ASSET"
  unzip -oq "$WGPU_DIR/$ASSET" -d "$WGPU_DIR"
else
  ok "wgpu-native already unpacked"
fi
[ -f "$WGPU_DIR/lib/libwgpu_native.dylib" ] || die "wgpu-native dylib missing after unzip"
[ -f "$WGPU_DIR/webgpu.h" ] || die "wgpu-native headers missing after unzip"

ok "Phase 01 (sources) complete"
