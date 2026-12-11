#!/usr/bin/env bash
# Phase 01 — fetch the pinned sources: Cycles, the two OFX bundles, wgpu-native.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"; source "$HERE/config.sh"; source "$HERE/lib.sh"
require_macos
mkdir -p "$NATRON_ROOT"

clone_at "$CYCLES_REPO"      "$CYCLES_REF"      "$CYCLES_DIR"
clone_at "$OPENFX_MISC_REPO" "$OPENFX_MISC_REF" "$OPENFX_MISC_DIR"
clone_at "$OPENFX_IO_REPO"   "$OPENFX_IO_REF"   "$OPENFX_IO_DIR"

# This repo vendors OpenFX HostSupport, SequenceParsing and breakpad as
# submodules.  A plain clone leaves them empty and CMake then fails on
# libs/OpenFX/HostSupport/src/ofxhBinary.cpp and
# libs/SequenceParsing/SequenceParsing.cpp.
if [ -f "$NATRON_DIR/.gitmodules" ]; then
  log "submodules: $(basename "$NATRON_DIR")"
  git -C "$NATRON_DIR" submodule update --init --recursive --depth 1
fi

# openfx-* need their Support / CImg submodules before cmake.
for d in "$OPENFX_MISC_DIR" "$OPENFX_IO_DIR"; do
  log "submodules: $(basename "$d")"
  git -C "$d" submodule update --init --recursive --depth 1
done

# wgpu-native v27 — SplatRender, FastVolumeRender and the LensDefocus GPU
# scatter link the release dylib.  The zip unpacks to
# include/webgpu/{wgpu,webgpu}.h + lib/libwgpu_native.dylib; Engine/CMakeLists
# adds $NATRON_WGPU_DIR/include/webgpu to the include path, which is what the
# sources' #include "wgpu.h" resolves against.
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
if [ ! -f "$WGPU_DIR/include/webgpu/wgpu.h" ] && [ ! -f "$WGPU_DIR/wgpu.h" ]; then
  die "wgpu-native headers missing after unzip (expected include/webgpu/wgpu.h)"
fi

ok "Phase 01 (sources) complete"
