#!/usr/bin/env bash
# Phase 07 — verify the STAGED install runs standalone (clean PATH) and loads all plugins.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"; source "$HERE/config.sh"; source "$HERE/lib.sh"
require_mingw
I="$INSTALL_DIR"
SCRIPT="$HERE/verify_natron.py"
[ -f "$SCRIPT" ] || die "verify_natron.py not found next to the scripts"
export NATRON_PYPLUGS_DIR="$I/Plugins/PyPlugs"   # verify_natron.py checks every PyPlug's node IDs exist

# Prefer the headless renderer; fall back to the GUI binary in interpreter mode.
if [ -f "$I/Renderer/NatronRenderer.exe" ]; then BIN_DIR="$I/Renderer"; BIN="NatronRenderer.exe"
elif [ -f "$I/App/Natron.exe" ];            then BIN_DIR="$I/App";      BIN="Natron.exe"
else die "no staged binary found in $I (run 06-install.sh first)"; fi

log "Verifying $BIN_DIR/$BIN with a CLEAN PATH (proves standalone — DLLs must come from the bundle)"
out="$(cd "$BIN_DIR" && PATH="/usr/bin:/c/Windows/System32:/c/Windows" \
      timeout 300 ./"$BIN" -t "$SCRIPT" </dev/null 2>&1 || true)"

# Print the signal lines. (Use here-strings below, NOT `echo | grep -q`: under
# `set -o pipefail`, grep -q exits early and SIGPIPEs echo -> false failure.)
grep -E "RESULT|Failed to import qtpy|DLL load failed" <<<"$out" || true

grep -q "RESULT DONE_OK" <<<"$out" || die "verification did not reach DONE_OK"
ok "engine + Python init OK (DONE_OK)"

if grep -q "fr.inria.built-in.CyclesRender" <<<"$out"; then ok "Cycles node present"
elif [ "${WITH_CYCLES:-1}" = "1" ]; then die "CyclesRender node missing (WITH_CYCLES=1)"
else ok "Cycles intentionally absent (WITH_CYCLES=0)"; fi

# All the per-plugin checks below grep the RESULT CHECK lines (2026-10-29) —
# the raw host log no longer prints per-plugin registration lines, which
# killed the old raw-stream greps (WriteOIIO sorts 6th in the capped CHECK
# write list, so the old check false-negatived on a healthy install).
grep -q "fr.inria.openfx.WriteOIIO" <<<"$out" || die "openfx-io (WriteOIIO) not loaded"
grep -q "eu.cimg."  <<<"$out" || die "CImg.ofx not loaded"
grep -q "net.fxarena.openfx.ReadSVG" <<<"$out" || die "Arena.ofx not loaded (ReadSVG missing)"
# SeExpr/SeExprSimple/SeNoise/SeGrain are built into IO.ofx only when openfx-io finds the
# SeExpr 2.11 library (MSYS2 package mingw-w64-x86_64-seexpr); 35 bundled PyPlugs need them.
grep -q "fr.inria.openfx.SeExprSimple" <<<"$out" || die "IO.ofx was built without SeExpr (SeExprSimple missing): is mingw-w64-x86_64-seexpr installed?"
grep -q "net.sf.openfx.SeNoise" <<<"$out" || die "IO.ofx was built without SeNoise"
grep -q "com.nikkit.openfx.SoftThreshold" <<<"$out" || die "NikKit.ofx not loaded (SoftThreshold missing)"
if [ -f "$I/Plugins/OFX/Natron/GridWrap.ofx.bundle/Contents/Win64/GridWrap.ofx" ]; then
  for id in gridwrap uvgen sharpenz timewarp zdefocusz; do
    grep -q "net.ofxlab.$id" <<<"$out" || die "OFX Lab plugin not loaded (net.ofxlab.$id missing)"
  done
else
  log "SKIP OFX Lab plugin check (ofxlab not built on this machine)"
fi
ok "OFX plugins loaded (openfx-io + CImg + Arena + SeExpr nodes + NikKit)"

# PyPlug dependencies: every node ID the bundled PyPlugs create must exist. Known exception:
# OpenFX.Yo.ResolveMath is a third-party plugin upstream does not bundle either (2 PyPlugs).
missing_deps="$(grep "RESULT PYPLUG_MISSING" <<<"$out" | grep -v "OpenFX.Yo.ResolveMath" || true)"
if [ -n "$missing_deps" ]; then
  echo "$missing_deps"
  die "bundled PyPlugs reference plugins this install does not have (see above)"
fi
ok "PyPlug dependencies satisfied ($(grep -o 'RESULT PYPLUG_DEPS checked=[0-9]*' <<<"$out" | cut -d= -f2) node IDs)"

# Qt image-format plugins (imageformats/qjpeg.dll etc.): jpg, tif, webp must be writable.
fmts="$(grep "RESULT QT_IMAGE_WRITE_FORMATS:" <<<"$out" || true)"
for f in jpg tiff webp; do
  grep -qw "$f" <<<"$fmts" || die "Qt image format '$f' missing (imageformats/ plugins not installed): $fmts"
done
ok "Qt image-format plugins present (jpg, tiff, webp)"

if grep -qi "Failed to import qtpy" <<<"$out"; then warn "qtpy import warning present (check DLL bundling in App/ and Renderer/)"
else ok "qtpy OK"; fi

# --- OpenUSD helper (bundled CPython 3.14 + usd-core) ---
USDH="$I/bin/usdhelper"
if [ -f "$USDH/python/python.exe" ] && [ -f "$USDH/usdhelper.py" ]; then
  usdver="$("$USDH/python/python.exe" "$USDH/usdhelper.py" --version 2>&1 || true)"
  grep -q "usdhelper" <<<"$usdver" || die "OpenUSD helper --version failed: $usdver"
  ok "OpenUSD helper OK ($usdver)"
  if [ -f "$USDH/usdhelper_native.exe" ]; then
    nver="$(cd "$USDH" && ./usdhelper_native.exe --version 2>&1 || true)"
    grep -q "usdhelper_native" <<<"$nver" || die "native OpenUSD helper --version failed: $nver"
    ok "native OpenUSD helper OK ($nver)"
  fi
  fixture="$NATRON_ROOT/Natron/tools/geoio-tests/assets/usd_cube.usda"
  if [ -f "$fixture" ]; then
    tmpd="$(mktemp -d)"
    if "$USDH/python/python.exe" "$USDH/usdhelper.py" --input "$fixture" --out "$tmpd/x.usdarc" >/dev/null 2>&1 \
       && [ -s "$tmpd/x.usdarc" ]; then
      ok "OpenUSD helper round-trip OK"
    else
      rm -rf "$tmpd"; die "OpenUSD helper round-trip failed"
    fi
    rm -rf "$tmpd"
  else
    log "SKIP OpenUSD helper round-trip (usd_cube fixture absent)"
  fi
else
  warn "OpenUSD helper not staged — ReadGeo USD uses tinyusdz fallback"
fi
ok "Phase 07 (verify) complete — install at $I is good"
