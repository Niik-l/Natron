#!/usr/bin/env bash
# Phase 06 — assemble a clean, relocatable install into $INSTALL_DIR.
# Layout mirrors what Natron resolves relative to its binary:
#   App/Natron.exe + DLLs + platforms/ ;  lib/pythonX.Y ;  Plugins/ ;  Resources/
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"; source "$HERE/config.sh"; source "$HERE/lib.sh"
require_mingw

B="$NATRON_ROOT/Natron/build-qt6"
I="$INSTALL_DIR"
PYV="$(py_ver)"   # e.g. 3.14
[ -f "$B/App/Natron.exe" ] || die "build output missing ($B/App/Natron.exe) — run 04-natron.sh first"

log "Staging install into $I (python $PYV)"
mkdir -p "$I/App/platforms" "$I/lib" \
         "$I/Plugins/OFX/Natron" "$I/Plugins/PyPlugs" "$I/Resources"

# OIDN loads its CPU device module at runtime by the UN-prefixed name, but
# MSYS2 ships it lib-prefixed — without this copy, Cycles denoise fails with
# "unsupported device type: CPU".
fix_oidn() { # dir
  if [ ! -f "$1/OpenImageDenoise_device_cpu.dll" ] && [ -f "$1/libOpenImageDenoise_device_cpu.dll" ]; then
    cp "$1/libOpenImageDenoise_device_cpu.dll" "$1/OpenImageDenoise_device_cpu.dll"
    ok "$(basename "$1"): staged un-prefixed OIDN CPU device module"
  fi
}

# RelWithDebInfo embeds the full DWARF in the exes (the VR/PostFX/Scene3D growth
# put the GUI binary at ~1.99 GB of mapped image); past ~1.9 GB the Windows loader
# rejects the PE outright ("This app can't run on your PC", 2026-11-15 — the
# headless Renderer at ~1.67 GB still loads, which is why 07-verify never caught
# it). The staged bundle gets the debug SECTIONS stripped while keeping the COFF
# symbol table (gdb backtraces still name functions); the full-symbol binaries
# remain in build-qt6 for dev debugging.
stage_exe() { # src dst
  cp "$1" "$2"
  strip --strip-debug "$2"
}

# --- GUI binary + bundled DLLs + Qt platform plugin ---
log "App: binary + DLLs"
stage_exe "$B/App/Natron.exe" "$I/App/Natron.exe"
cp "$MINGW"/bin/*.dll "$I/App/"
fix_oidn "$I/App"
cp "$MINGW/share/qt6/plugins/platforms/qwindows.dll" "$I/App/platforms/"
# Qt image-format plugins: Qt has only PNG/BMP/PPM built in; JPEG, TIFF, WebP, SVG,
# GIF, ICO... are plugins. Natron itself reads images through OpenImageIO, but
# PySide6 scripts and PyPlugs using QImage/QPixmap had no JPEG writer in the
# portable (user report 2026-10-04). The Linux AppImage already bundles the set.
# Their extra DLLs (libmng-2, Qt6Svg) come with the bin/*.dll sweep above.
mkdir -p "$I/App/imageformats"
cp "$MINGW"/share/qt6/plugins/imageformats/*.dll "$I/App/imageformats/"

# --- Headless renderer (optional) ---
if [ "${STAGE_RENDERER:-1}" = "1" ]; then
  log "Renderer: binary + DLLs"
  mkdir -p "$I/Renderer/platforms"
  stage_exe "$B/Renderer/NatronRenderer.exe" "$I/Renderer/NatronRenderer.exe"
  cp "$MINGW"/bin/*.dll "$I/Renderer/"
  fix_oidn "$I/Renderer"
  cp "$MINGW/share/qt6/plugins/platforms/qwindows.dll" "$I/Renderer/platforms/"
  mkdir -p "$I/Renderer/imageformats"
  cp "$MINGW"/share/qt6/plugins/imageformats/*.dll "$I/Renderer/imageformats/"
fi

# FastVolumeRender runtime: wgpu-native isn't an MSYS2 package, so the DLL
# must come from the build's wgpu dir (only present when the node was built).
if [ -f "$NATRON_ROOT/wgpu/wgpu_native.dll" ]; then
  cp "$NATRON_ROOT/wgpu/wgpu_native.dll" "$I/App/"
  if [ "${STAGE_RENDERER:-1}" = "1" ]; then
    cp "$NATRON_ROOT/wgpu/wgpu_native.dll" "$I/Renderer/"
  fi
  ok "staged wgpu_native.dll (FastVolumeRender)"
fi

# Cycles GPU kernels (WITH_CUDA=1): Cycles loads them from lib/ next to the exe.
KDIR="$NATRON_ROOT/cycles/build/src/kernel"
if [ "${WITH_CUDA:-0}" = "1" ] && ls "$KDIR"/kernel_*.zst >/dev/null 2>&1; then
  for d in App Renderer; do
    [ -d "$I/$d" ] || continue   # Renderer/ only with STAGE_RENDERER=1
    mkdir -p "$I/$d/lib"
    cp "$KDIR"/kernel_*.zst "$I/$d/lib/"
  done
  ok "staged $(ls "$KDIR"/kernel_*.zst | wc -l) Cycles GPU kernels (App/lib, Renderer/lib)"
fi

# --- Python standard library (+ PySide6, qtpy live in its site-packages) ---
log "Python stdlib (lib/python$PYV)"
rm -rf "$I/lib/python$PYV"
cp -r "$MINGW/lib/python$PYV" "$I/lib/python$PYV"

# --- OpenUSD helper (bundled CPython 3.14 embeddable + usd-core wheel) ---
# The MSYS2 Python cannot load the MSVC usd-core wheel (it links python314.dll,
# while MSYS2 ships libpython3.14.dll), so ship the official embeddable runtime
# plus the cp314 wheel. Staged at bin/usdhelper; ReadGeo auto-discovers it, so
# the OpenUSD import path is on by default with no environment variables.
USDH_SRC="$NATRON_ROOT/Natron/tools/usdhelper"
USDH_VENDOR="$USDH_SRC/vendor"
USDH_PYZIP="$USDH_VENDOR/python-3.14.0-embed-amd64.zip"
USDH_WHEEL="$USDH_VENDOR/usd_core-26.11-cp314-none-win_amd64.whl"
USDH_NP_WHEEL="$USDH_VENDOR/numpy-2.5.5-cp314-cp314-win_amd64.whl"
if [ -f "$USDH_PYZIP" ] && [ -f "$USDH_WHEEL" ]; then
  log "OpenUSD helper (python 3.14 embeddable + usd-core 26.11)"
  rm -rf "$I/bin/usdhelper"
  mkdir -p "$I/bin/usdhelper/python/Lib/site-packages"
  cp "$USDH_SRC/usdhelper.py" "$I/bin/usdhelper/"
  ( cd "$I/bin/usdhelper/python" && unzip -oq "$USDH_PYZIP" )
  ( cd "$I/bin/usdhelper/python/Lib/site-packages" && unzip -oq "$USDH_WHEEL" )
  # NumPy accelerates the helper's large-mesh primvar expansion (optional; the
  # helper falls back to pure Python when it is absent).
  if [ -f "$USDH_NP_WHEEL" ]; then
    ( cd "$I/bin/usdhelper/python/Lib/site-packages" && unzip -oq "$USDH_NP_WHEEL" )
  fi
  printf 'python314.zip\n.\nLib/site-packages\nimport site\n' \
    > "$I/bin/usdhelper/python/python314._pth"
  # Optional native helper (MSVC + usd_ms.dll). Static mesh scenes go through
  # this; ReadGeo falls back to the Python helper for unsupported features.
  USDH_NATIVE="$USDH_SRC/native/build/usdhelper_native.exe"
  if [ -f "$USDH_NATIVE" ]; then
    cp "$USDH_NATIVE" "$I/bin/usdhelper/"
    for f in usd_ms.dll tbb12.dll tbbmalloc.dll tbbmalloc_proxy.dll; do
      [ -f "$I/bin/usdhelper/python/Lib/site-packages/pxr/$f" ] && \
        cp "$I/bin/usdhelper/python/Lib/site-packages/pxr/$f" "$I/bin/usdhelper/"
    done
    for f in python314.dll vcruntime140.dll vcruntime140_1.dll; do
      [ -f "$I/bin/usdhelper/python/$f" ] && \
        cp "$I/bin/usdhelper/python/$f" "$I/bin/usdhelper/"
    done
    [ -f "$USDH_SRC/native/build/msvcp140.dll" ] && \
      cp "$USDH_SRC/native/build/msvcp140.dll" "$I/bin/usdhelper/"
    ok "native OpenUSD helper staged (usdhelper_native.exe)"
  fi
  usdver="$("$I/bin/usdhelper/python/python.exe" -c "from pxr import Usd; print('.'.join(map(str,Usd.GetVersion())))" 2>/dev/null || true)"
  if [ -n "$usdver" ]; then
    ok "OpenUSD helper staged (usd $usdver)"
  else
    warn "OpenUSD helper staged but pxr import failed — ReadGeo falls back to tinyusdz"
  fi
else
  warn "OpenUSD helper vendor files missing (tools/usdhelper/vendor) — skipping; ReadGeo USD uses tinyusdz"
fi

# --- OFX plugins into .ofx.bundle/Contents/Win64 ---
log "OFX plugins (Misc, CImg, IO, Arena)"
install_ofx() { # name srcpath
  local n="$1" src="$2" d="$I/Plugins/OFX/Natron/$1.ofx.bundle/Contents/Win64"
  mkdir -p "$d"; cp "$src" "$d/$1.ofx"
}
install_ofx Misc "$NATRON_ROOT/openfx-misc/build/Misc.ofx"
install_ofx CImg "$NATRON_ROOT/openfx-misc/build/CImg.ofx"
install_ofx IO   "$NATRON_ROOT/openfx-io/build/IO.ofx"
install_ofx Arena "$NATRON_ROOT/openfx-arena/build/Arena.ofx"
install_ofx NikKit "$NATRON_ROOT/nik-kit-natron/build/NikKit.ofx"
for p in GridWrap UVGen SharpenZ TimeWarp ZDefocusZ; do
  src="$NATRON_ROOT/ofxlab-build/$p.ofx"
  if [ -f "$src" ]; then install_ofx "$p" "$src"; else log "SKIP optional ofxlab plugin $p (not built)"; fi
done
# Arena needs ImageMagick's config files (delegates, colors, policy) at runtime;
# the DLLs come with the DLL sweep above; MSYS2 ImageMagick resolves <dll dir>/../etc.
if [ -d "$MINGW/etc/ImageMagick-7" ]; then
  mkdir -p "$I/etc"
  cp -r "$MINGW/etc/ImageMagick-7" "$I/etc/"
fi

# --- PyPlugs: built-ins (from the build's POST_BUILD) + community pack ---
log "PyPlugs (built-in + community)"
[ -d "$B/Plugins/PyPlugs" ] && cp -r "$B/Plugins/PyPlugs/." "$I/Plugins/PyPlugs/" || warn "no built-in PyPlugs found in build tree"
cp -r "$NATRON_ROOT/natron-plugins/." "$I/Plugins/PyPlugs/"
# nik-kit-natron's PyPlugs (menu group "Nik Kit") live in their own folder
if ls "$NATRON_ROOT/nik-kit-natron/pyplugs"/*/ >/dev/null 2>&1; then
  mkdir -p "$I/Plugins/PyPlugs/NikKit"
  cp -r "$NATRON_ROOT/nik-kit-natron/pyplugs"/*/ "$I/Plugins/PyPlugs/NikKit/"
fi
# Drop the upstream .git metadata — it shouldn't ship in a deployable
# bundle (and adds ~100 MB of dead weight).
rm -rf "$I/Plugins/PyPlugs/.git"

# --- Licences: Natron's GPL + the vendored MIT libraries ReadGeo links (cgltf, ufbx) ---
# MIT requires the licence text to accompany binary distributions.
log "Licenses"
mkdir -p "$I/Licenses"
cp "$NATRON_ROOT/Natron/LICENSE.txt" "$I/Licenses/Natron-LICENSE.txt"
cp "$NATRON_ROOT/Natron/libs/cgltf/LICENSE" "$I/Licenses/cgltf-LICENSE.txt"
cp "$NATRON_ROOT/Natron/libs/ufbx/LICENSE" "$I/Licenses/ufbx-LICENSE.txt"

# --- OpenColorIO configs: reuse local copy if present, else download (non-fatal) ---
if [ -d "$I/Resources/OpenColorIO-Configs" ]; then
  ok "OCIO configs already present"
elif [ -d "$B/Resources/OpenColorIO-Configs" ]; then
  log "OCIO configs (reusing local copy)"; cp -r "$B/Resources/OpenColorIO-Configs" "$I/Resources/OpenColorIO-Configs"
else
  log "OCIO configs (downloading Natron-v2.4)"
  if ( cd "$I/Resources" \
       && curl -L -s -S https://github.com/NatronGitHub/OpenColorIO-Configs/archive/Natron-v2.4.tar.gz -o ocio.tgz \
       && tar xzf ocio.tgz && mv OpenColorIO-Configs-Natron-v2.4 OpenColorIO-Configs && rm -f ocio.tgz ); then
    ok "OCIO configs installed"
  else
    warn "OCIO download failed — Natron still runs (color presets unavailable). Re-run 06 to retry."
  fi
fi

ok "Phase 06 (install) complete — staged at $I"
