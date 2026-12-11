# Building Natron on macOS

These instructions cover the macOS port of the **Natron 3D fork**
(`Niik-l/Natron`, branch **`mac-port`**).  The rest of the old macOS text
(MacPorts, Qt4/Qt5, Python 2.7, OS X 10.6–10.14, Xcode builds) is obsolete and
has been removed; this file describes the tree that is actually verified.

The port targets **macOS 14.0 and newer**, builds **x86_64** today (runs on
Apple Silicon under Rosetta 2), and produces a self-contained `Natron.app` that
needs no Homebrew, no `/Library/OFX` and no environment variables.

## Quick start

```sh
git clone --recursive -b mac-port https://github.com/Niik-l/Natron.git
cd Natron
tools/mac-build/build-all.sh
# -> dist/Natron.app  +  dist/Natron.dmg
```

`--recursive` matters: `libs/OpenFX`, `libs/SequenceParsing` and `libs/google-breakpad`
are submodules, and CMake fails on missing HostSupport sources without them.
`01-sources.sh` initialises them too, so a plain clone also works.

`build-all.sh` is idempotent: re-running it re-fetches the pinned sources and
rebuilds only what changed.  Each phase also runs standalone
(`tools/mac-build/03-cycles.sh`, ...) — see
[`tools/mac-build/README.md`](tools/mac-build/README.md).

## Requirements

| | |
|---|---|
| OS | macOS 14 (Sonoma) or newer |
| Toolchain | Xcode command line tools (`xcode-select --install`); full Xcode is not needed |
| Package manager | **Miniforge3** (conda-forge). Homebrew is a dead end on Intel macOS here: Tier-3, source-only, and parts of the stack want full Xcode.app |
| Disk | ~20 GB (Cycles build tree ~4 GB, app bundle ~600 MB) |
| CPU | any; 4+ cores recommended (a full build is ~1–1.5 h on 4 cores) |

## What the build does

| Phase | Result |
|---|---|
| 00 | conda env `natron` (Qt 6.12, PySide6, OIIO/OCIO/EXR, OpenVDB, Embree, OIDN, TBB, OpenSubdiv), C++ **Alembic 1.8.8** from source, flat Imath headers |
| 01 | Cycles and the two OFX bundles at pinned refs, wgpu-native v27 |
| 02 | **OpenPGL 0.7** (Cycles path guiding) |
| 03 | Cycles static libraries: CPU, deep output, OpenSubdiv, path guiding |
| 04 | `build-mac/App/Natron.app` + `NatronRenderer` |
| 05 | openfx-io (Read/Write/OIIO) and openfx-misc (Grade, Merge, Blur, ...) |
| 06 | OCIO configs, dylib collection, ad-hoc signing, DMG |

The only file you normally edit is `tools/mac-build/config.sh` (jobs, feature
switches, deployment target, pinned refs).

## Running

The bundled app is self-contained:

```sh
open dist/Natron.app
```

The DMG (`dist/Natron.dmg`) adds an `Applications` symlink and a `README.txt`.
It is **ad-hoc signed, not notarized**, so the first launch needs
right-click → Open (or `xattr -dr com.apple.quarantine /Applications/Natron.app`).

A development build (`build-mac/App/Natron.app`) expects its resources from the
source tree and is not relocatable:

```sh
NATRON_RESOURCES_PATH=$PWD/Resources \
NATRON_PLUGIN_PATH=$PWD/build-mac/Plugins \
OFX_PLUGIN_PATH=$HOME/openfx-io/build/Plugins:$HOME/openfx-misc/build \
OCIO=$PWD/build-mac/Resources/OpenColorIO-Configs/natron/config.ocio \
FONTCONFIG_PATH=$CONDA_PREFIX/etc/fonts \
  build-mac/App/Natron.app/Contents/MacOS/Natron
```

Over SSH the GUI must be launched into the logged-in Aqua session, or it
blocks before Qt initialises (no window, ~0% CPU):

```sh
sudo launchctl asuser $(id -u) sudo -u $USER env <VARS ABOVE> \
  build-mac/App/Natron.app/Contents/MacOS/Natron
```

## What is macOS-specific

- **OpenGL 4.1 core, no compatibility profile.** The 2D viewer, 3D viewport, VR
  viewer and histogram were written against the fixed-function pipeline.
  `Gui/GLCompat.{h,cpp}` emulates it (matrix stacks, `glBegin/glEnd`, client
  arrays, legacy state) and the app sets a global 4.1 core `QSurfaceFormat`.
  Every shader involved is `#version 410 core`.
- **Cycles is CPU-only.** `CyclesRenderer` selects devices with
  `DEVICE_MASK_CUDA`; there is no Metal backend, and the deep port does not
  compile for Metal.  Deep output, OpenSubdiv and path guiding work.
- **wgpu/Metal** covers SplatRender (3D Gaussian splats), FastVolumeRender and
  the LensDefocus GPU scatter through wgpu-native v27.
- **OFX plugins must be `.ofx.bundle/Contents/MacOS/...`** — the scanner does
  not look at bare `.ofx` files.  Both openfx-io and openfx-misc build bundles.
- **Deployment target 14.0 for every component**, including the libraries that
  end up in `Contents/Frameworks`.

## Known gaps

- Not notarized (no Developer ID), so Gatekeeper needs the right-click path.
- No native arm64 build yet; everything is x86_64 (Rosetta 2).
- Cycles GPU: unimplemented on macOS, and unverified on Windows/Linux too.
- The histogram and the colour picker read CPU-rendered tiles: leave
  *Preferences → GPU → OpenGL Rendering* at its default (not "Enabled").
- SplatRender falls back to the CPU above wgpu's default buffer limits
  (~1M splats at 1080p). The image is correct, just slower.
- LensDefocus GPU scatter is compiled in but has not been exercised.

## Troubleshooting

| Symptom | Cause / fix |
|---|---|
| `dyld: symbol not found … KnobPassTable` at launch | `NATRON_CYCLES=OFF` build without the `#ifdef NATRON_CYCLES` guards; they are in the branch |
| `moc_CyclesRender*.cpp: No such file` | stale AUTOMOC cache after enabling Cycles — `04-natron.sh` clears it |
| Viewer shows only the checkerboard | `Gui/GLCompat.h` missing from `ViewerGLPrivate.cpp` |
| Read dialog freezes for ~45 s | `FileSystemModel` gatherer waits; fixed by the bounded-wait patch |
| `internalDecoderNode … render action failed` | no OFX IO bundle on `OFX_PLUGIN_PATH` |
| `Invalid OCIO config` / `Color space 'sRGB' could not be found` | `OCIO` unset or pointing at nothing; use `…/OpenColorIO-Configs/natron/config.ocio` |
| Histogram empty with GPU rendering on | expected; switch OpenGL Rendering to Disabled |
| App runs, Finder shows a generic icon | `Contents/Resources/Icon.icns` missing (POST_BUILD copy) |
| `-NOTFOUND` in the link line | OpenPGL/OpenSubdiv libraries not found — rerun phases 00/02 |

## arm64

Every dependency in `environment-macos.yml` ships arm64, and the CMake logic is
architecture-neutral, but no arm64 build has been run yet: the port was
developed on an x86_64 macOS guest.  The intended path is a GitHub Actions
`macos-14`/`macos-15` job using the same `tools/mac-build` phases; the
`x86_64`-specific pieces to audit are the glad/OpenGL headers, the gatherer
thread code, and any `__x86_64__` assumptions in `Global/ProcInfo.cpp`.
