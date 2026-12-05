#!/bin/sh
# Build a tester DMG from the bundled app.
#   tools/macos-dmg.sh [dist/Natron.app] [dist/Natron.dmg]
set -e

APP=${1:-dist/Natron.app}
OUT=${2:-dist/Natron.dmg}
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
cd "$ROOT"

[ -d "$APP" ] || { echo "no $APP - run tools/macos-bundle.py first"; exit 1; }

VER=$(/usr/libexec/PlistBuddy -c "Print :CFBundleShortVersionString" "$APP/Contents/Info.plist" 2>/dev/null || echo 2.6)
STAMP=$(date +%Y%m%d)
BUILD="$VER-$STAMP"

# stamp the build so bug reports identify it
/usr/libexec/PlistBuddy -c "Set :CFBundleVersion $BUILD" "$APP/Contents/Info.plist" 2>/dev/null || \
  /usr/libexec/PlistBuddy -c "Add :CFBundleVersion string $BUILD" "$APP/Contents/Info.plist"

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

ditto "$APP" "$TMP/Natron.app"
ln -s /Applications "$TMP/Applications"

cat > "$TMP/README.txt" <<EOF
Natron $BUILD - macOS test build
================================

Requirements
  * macOS 14 (Sonoma) or newer
  * Intel Mac, or Apple Silicon with Rosetta 2
    (macOS asks to install Rosetta on the first launch; this build is x86_64)

Install
  1. Drag Natron.app into the Applications folder.
  2. First launch: right-click Natron.app -> Open -> Open.
     (The build is ad-hoc signed, not notarized by Apple, so Gatekeeper asks
     once. If macOS refuses to open it, run in Terminal:)

         xattr -dr com.apple.quarantine /Applications/Natron.app

What is included
  * 2D compositing, viewers, 3D viewport
  * Cycles (CPU) with native deep output, OpenSubdiv subdivision,
    OpenPGL path guiding
  * SplatRender (3D Gaussian splats, Metal via wgpu)
  * FastVolumeRender, VR filters + VR viewer
  * OFX: openfx-io (Read/Write/OCIO) and openfx-misc (Grade, Merge, Blur, ...)

Known gaps
  * x86_64 only (runs under Rosetta on Apple Silicon)
  * GPU rendering for Cycles is CUDA-only upstream and is not available here
  * Histogram and the colour picker need Preferences > GPU > OpenGL Rendering
    = Disabled (the default on this build)

Reporting a bug
  Please include the build string above, your macOS version, the exact steps,
  and the console output (Console.app, filter "Natron") or the text shown in
  the node's error badge.
EOF

rm -f "$OUT"
hdiutil create -volname "Natron $BUILD" -srcfolder "$TMP" -ov -format UDZO "$OUT" >/dev/null
echo "dmg: $OUT ($(du -h "$OUT" | cut -f1))"
