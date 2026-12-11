# Building Natron from Source (Windows / MSYS2)

A step-by-step guide to building Natron from source with Qt6, PySide6, and Python 3.14 on Windows using MSYS2. Includes the 3D system, Cycles renderer, and OFX plugins.

> **Two ways to build:**
> - **Automated (easiest, best for repeat builds):** the `tools/win-build/` script set runs
>   this whole process for you — edit `config.sh`, then `./build-all.sh`. See
>   `tools/win-build/README.md`.
> - **Manual (this document):** full control, and the place to start if you want to
>   understand each step or debug a failure. The scripts are generated from these
>   instructions — so when something breaks, come back here.
>
> **Linux:** built on GitHub Actions rather than by hand — `linux-portable.yml` (the
> distributable AppImage, runs on Rocky 8+/any current distro) and `linux-build.yml`
> (Fedora-native). See [Linux Build (GitHub Actions)](#linux-build-github-actions) near the end.

**Disk space:** A core Natron build (`build-qt6/`, no Cycles/plugins/DLL bundling) is ~4 GB with debug info (`Natron.exe` is ~819 MB, or ~1.2 GB once Cycles is statically linked). The **full** setup in this guide — Cycles + OFX plugins + community PyPlugs + OCIO configs + DLLs bundled into both `App/` and `Renderer/` — totals **~12 GB** for the Natron tree itself, or **~14 GB** including the sibling source repos (`cycles/`, `openfx-misc/`, `openfx-io/`, `natron-plugins/`) cloned next to it. Biggest contributors: debug symbols in the two executables, ~1.1 GB of bundled DLLs per binary, build intermediates, and ~940 MB of OCIO configs. **Stripping debug symbols** (`strip Natron.exe NatronRenderer.exe` or building with `-DCMAKE_BUILD_TYPE=RelWithDebInfo`) cuts each executable from ~1 GB to roughly 100-200 MB — worth doing for distribution, but keep an unstripped copy if you want usable crash backtraces.

---

## 0. Pre-flight: Strawberry Perl Check

**Do this first.** If Strawberry Perl is installed, its bundled GCC will silently conflict with MSYS2's GCC and cause confusing build failures (shiboken crashes, moc crashes, wrong headers).

Pick one of:
- **Uninstall Strawberry Perl**
- **Remove it from Windows PATH** before building: Settings → Environment Variables → remove any `C:\Strawberry\...` entries from `Path`

> **If you're using the `tools/win-build/` automated scripts:** they prepend `mingw64/bin` to PATH before invoking any build tool, so MSYS2's GCC wins lookup regardless of whether Strawberry Perl is installed. You can skip this step on the script path.
- **Leave it installed and on PATH, but always prepend `/c/msys64/mingw64/bin` to `PATH` inside the MINGW64 shell** so MSYS2's GCC wins lookup. Step 4 already does this with `export PATH="/c/msys64/mingw64/bin:$PATH"` — extend the same pattern to any extra build scripts you write.

---

## 1. Install MSYS2

Download and install MSYS2 from https://www.msys2.org/

Default install path: `C:\msys64`

After installing, open **MSYS2 MINGW64** terminal (not the regular MSYS2 terminal).

---

## 2. Install Dependencies

Run these commands in the MSYS2 MINGW64 terminal:

> **Do the full `pacman -Syu` — don't skip it.** MSYS2 is rolling-release and does
> **not** support partial upgrades. If you `pacman -S` individual packages without a
> preceding full `-Syu`, you can get soname mismatches between a freshly-pulled lib and
> a not-upgraded transitive dependency. The one that bites here is **`openjph`** (a
> JPEG2000/HTJ2K codec pulled in transitively via `libheif` → OpenImageIO): its DLL is
> version-stamped (`libopenjph-0.27.dll`, `libopenjph-0.28.dll`, …) and the soname bumps
> on **every minor release**. So if `libheif` was built against `0.27` but `openjph` is
> now `0.28` (or the reverse), the exact-named DLL is gone and **both `Natron.exe` and
> `NatronRenderer.exe` exit at startup** — `0xc0000135` / STATUS_DLL_NOT_FOUND under gdb
> ("During startup program exited with code 0xc0000135"), or exit 127 from the terminal.
> A related variant is `0xc0000139` / STATUS_ENTRYPOINT_NOT_FOUND (DLL present, missing a
> symbol). The fix for all of these is a **full `pacman -Syu`** — do **not** try to repair
> it with a targeted `pacman -S <pkg>`, which is itself a partial upgrade and can make it
> worse. See the **`0xc0000135` / `0xc0000139` startup** troubleshooting entry below.

```bash
# Update MSYS2 first (full sync — avoids partial-upgrade soname mismatches)
pacman -Syu

# Core build tools
pacman -S --noconfirm \
  mingw-w64-x86_64-toolchain \
  mingw-w64-x86_64-cmake \
  git

# Qt6 + Python bindings
pacman -S --noconfirm \
  mingw-w64-x86_64-qt6-base \
  mingw-w64-x86_64-pyside6 \
  mingw-w64-x86_64-shiboken6

# Required libraries
pacman -S --noconfirm \
  mingw-w64-x86_64-python \
  mingw-w64-x86_64-python-qtpy \
  mingw-w64-x86_64-boost \
  mingw-w64-x86_64-cairo \
  mingw-w64-x86_64-expat \
  mingw-w64-x86_64-openvdb \
  mingw-w64-x86_64-alembic

# For OFX plugins (Read/Write/Blur nodes)
pacman -S --noconfirm \
  mingw-w64-x86_64-openimageio \
  mingw-w64-x86_64-openexr \
  mingw-w64-x86_64-opencolorio \
  mingw-w64-x86_64-ffmpeg \
  mingw-w64-x86_64-libraw \
  mingw-w64-x86_64-libpng
```

> **Note:** `mingw-w64-x86_64-alembic` is a *soft* dependency — if it's missing,
> cmake prints "Alembic not found" and the build SILENTLY produces a Natron
> without .abc support (ReadGeo limited; ReadAlembicArchive/Camera/Transform and
> the matchmove ingest all degraded). Don't skip it.
>
> glTF / GLB and FBX import need **no extra package**: the loaders (cgltf, ufbx)
> are vendored under `libs/` and built by the top-level CMake.
>
> **Note:** `mingw-w64-x86_64-openvdb` is required by Cycles' VDB image loader.
> Without it, the Natron + Cycles link step fails with `undefined reference to
> ccl::VDBImageLoader::VDBImageLoader(...)`. Pull it in even if you don't plan
> on building Cycles immediately — installing it doesn't add runtime cost.

---

## 3. Clone the Repository

Pick a parent directory for your projects and stash it in `NATRON_ROOT` — the rest of this doc refers to `$NATRON_ROOT` rather than any hardcoded path. Add the `export` line to your `~/.bashrc` if you want it persistent across MSYS2 sessions.

```bash
# Wherever you keep source trees — adjust to your preference.
# Examples: /d/projects   /c/Users/$USER/code   /e/dev   ~/projects
export NATRON_ROOT=/d/projects
mkdir -p $NATRON_ROOT
cd $NATRON_ROOT

# Windows: allow paths longer than 260 characters first, or the clone can die with
# "Filename too long" on a Qt patch under tools/jenkins/ (one-time, user-wide).
git config --global core.longpaths true

# Clone Natron
git clone https://github.com/Niik-l/Natron.git
cd Natron
git checkout RB-2.6

# Initialize submodules (OpenFX, SequenceParsing, google-test, etc.)
git submodule update --init --recursive
```

---

## 4. Configure with CMake

> **Build order tip.** If you want Cycles, **build Cycles first** (§10) and then
> configure Natron once with `-DNATRON_CYCLES=ON` (lines shown below). Doing
> Natron first then re-running `cmake ..` with Cycles on later forces an
> AUTOMOC cache reset (`rm -rf Engine/NatronEngine_autogen`) — avoidable.

```bash
# Create build directory
mkdir build-qt6
cd build-qt6

# Set environment variables (needed in every new terminal session)
# If using MSYS2 MINGW64 terminal, PATH is already set — but LLVM_INSTALL_DIR is still needed
export PATH="/c/msys64/mingw64/bin:$PATH"
export LLVM_INSTALL_DIR=C:/msys64/mingw64

# Configure
# To enable Cycles, append the three -DNATRON_CYCLES_* lines below
# (requires Cycles built first — see step 10):
cmake .. -G "MinGW Makefiles" \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DNATRON_QT6=ON \
  -DNATRON_BUILD_TESTS=OFF \
  -DCMAKE_C_COMPILER=/c/msys64/mingw64/bin/gcc.exe \
  -DCMAKE_CXX_COMPILER=/c/msys64/mingw64/bin/g++.exe \
  -DCMAKE_MAKE_PROGRAM=/c/msys64/mingw64/bin/mingw32-make.exe \
  -DPython3_EXECUTABLE=/c/msys64/mingw64/bin/python3.exe \
  -DPython_EXECUTABLE=/c/msys64/mingw64/bin/python3.exe \
  -DPython3_ROOT_DIR=/c/msys64/mingw64 \
  -DPython_ROOT_DIR=/c/msys64/mingw64 \
  -DNATRON_LLVM_INSTALL_DIR=C:/msys64/mingw64
  # Optional — enable Cycles:
  # -DNATRON_CYCLES=ON \
  # -DNATRON_CYCLES_DIR=$NATRON_ROOT/cycles \
  # -DNATRON_CYCLES_BUILD_DIR=$NATRON_ROOT/cycles/build
```

You should see output ending with:
```
-- Configuring done
-- Generating done
-- Build files have been written to: ...
```

### Optional — FastVolumeRender (GPU VDB volume node)

`FastVolumeRender` is a real-time GPU volume renderer (see `NODE_REGISTRY.md`). It is
**off by default** and depends on **wgpu-native**, which is **not vendored in this repo**.

> **Automated builds:** `tools/win-build/04-natron.sh` auto-enables the node when a
> **`wgpu/` directory sits next to the `Natron/` checkout** (i.e. `$NATRON_ROOT/wgpu`
> containing `webgpu.h`, `wgpu.h`, `wgpu_native.dll` — step 1 below), and `06-install.sh`
> stages the DLL into App/ and Renderer/. Without that folder the scripts build a Natron
> **without** FastVolumeRender — which is how the 2026-08-02 release shipped missing it.

1. **Get wgpu-native** — `webgpu.h`, `wgpu.h`, and the runtime DLL. Either download a
   release from <https://github.com/gfx-rs/wgpu-native/releases>, or extract them from the
   `wgpu` Python wheel (`.../site-packages/wgpu/resources/`). Put the two headers + the DLL
   in one directory, and **rename the DLL to exactly `wgpu_native.dll`** (the import-table
   name — the release file may be `wgpu_native-release.dll`).

2. **Configure** with two extra flags appended to the `cmake` line above:
   ```bash
   -DNATRON_FASTVOLUME=ON \
   -DNATRON_WGPU_DIR=/path/to/your/wgpu
   ```
   With `NATRON_CYCLES=ON` the OpenVDB stack is already linked via Cycles; the FastVolume
   block links its own OpenVDB stack only `if(NOT NATRON_CYCLES)`.

3. **Deploy the DLL** next to BOTH executables after building (it must sit beside each `.exe`
   at runtime — `Natron` and `NatronRenderer` are separate targets):
   ```bash
   cp /path/to/your/wgpu/wgpu_native.dll build-qt6/App/
   cp /path/to/your/wgpu/wgpu_native.dll build-qt6/Renderer/
   ```

> **GPU note:** verified on NVIDIA only; cross-vendor via DX12/Vulkan, so AMD/Intel should
> work but are untested. With no compatible GPU/driver the node shows an error and skips the
> render (no crash). See the FastVolumeRender row in `NODE_REGISTRY.md`.

> **Which wgpu-native:** **v27.0.4.0** — its `webgpu.h` + `wgpu.h` are byte-identical to the
> headers this node was developed against (other v27 releases differ). Keep the headers and
> the library from the same release.

> **macOS:** use `wgpu-macos-<arch>-release.zip` from the same v27.0.4.0 release.
> `Engine/CMakeLists.txt` links `libwgpu_native.dylib` (its install name is
> `@rpath/libwgpu_native.dylib`), adds an `@loader_path` rpath, and the App /
> Renderer CMakeLists copy the dylib next to `Natron` and `NatronRenderer` after
> linking, so nothing has to be deployed by hand. Point `-DNATRON_WGPU_DIR` at the
> extracted zip (it contains `include/webgpu/{webgpu,wgpu}.h` and
> `lib/libwgpu_native.dylib`). Verified 2026-12-05 on x86_64 macOS 26.7 with
> `ReadSplats -> SplatRender -> Write` (Metal backend, 932k splats, 1080p in ~3 s).
> `opensubdiv`/OpenPGL are unrelated; OpenVDB comes from Cycles when
> `NATRON_CYCLES=ON`, otherwise the block links the system `openvdb`.
>
> **Linux:** `Engine/CMakeLists.txt` links the release's **static** `libwgpu_native.a`
> instead of the DLL (the release's `libwgpu_native.so` has no SONAME, so linking it would
> bake the build path into Natron). wgpu is then compiled into Natron — nothing extra to
> ship. At runtime it uses **Vulkan**, so the machine needs a Vulkan driver (the NVIDIA
> driver, or Mesa's `mesa-vulkan-drivers`). The Linux CI build does all of this; see
> [Linux Build (GitHub Actions)](#linux-build-github-actions).

---

## 5. Build Natron

```bash
# Make sure LLVM_INSTALL_DIR is set (needed for shiboken6)
export LLVM_INSTALL_DIR=C:/msys64/mingw64

# Build (use -j2 to avoid parallel build issues)
mingw32-make -j2

# If you hit "ar: malformed archive" or race conditions, drop to single-threaded:
# mingw32-make -j1
```

This will take 5-15 minutes depending on your machine (`-j1` is slower but always reliable). When complete you'll see:
```
[100%] Built target Natron
```

Two executables are produced:
- `build-qt6/App/Natron.exe` — interactive GUI
- `build-qt6/Renderer/NatronRenderer.exe` — CLI batch renderer (headless, no Qt window)

> **Standalone launch:** §9b's DLL bundling targets `App/`. For a standalone `NatronRenderer.exe` you need to bundle DLLs into `Renderer/` too — running `NatronRenderer.exe` from `Renderer/` with no DLLs adjacent (or a clean PATH) exits 127 / silently fails Python init. The Python stdlib at `build-qt6/lib/` is shared by both binaries; only the per-binary DLLs need duplicating.

---

## 6. Build OFX Plugins (optional but recommended)

Without plugins, Natron has no Read/Write/Blur/Merge nodes. You need two plugin repos:

### openfx-misc (Blur, Merge, Transform, etc.)

```bash
cd $NATRON_ROOT  # same parent directory as Natron
git clone https://github.com/NatronGitHub/openfx-misc.git
cd openfx-misc
git submodule update --init --recursive

# Fetch the pinned CImg.h + patched inpaint.h required by the CImg.ofx
# target. The version pin (CIMGVERSION) + the dtschump/CImg URL live in
# openfx-misc's own CImg/Makefile — this fetch mechanism is upstream
# (NatronGitHub/openfx-misc), not anything our fork adds. Future openfx-misc
# clones will pick up newer pins automatically.
#
# Skipping this step makes `mingw32-make` exit with code 2 after `Misc.ofx`
# builds — and any community PyPlug that uses an `eu.cimg.*` / `net.sf.cimg.*`
# node (e.g. zDefocus) then fails at instantiation. Only safe to skip if
# you're NOT installing the community PyPlug pack in §7.5.
#
# CImg 2.9.9 (commit b33dcc8f9f1acf1f276ded92c04f8231f6c23fcd) is verified to
# build cleanly with GCC 15.2.0 — no extra compiler workaround needed.
(cd CImg && mingw32-make CImg.h)

mkdir build && cd build

cmake .. -G "MinGW Makefiles" \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_CXX_COMPILER=/c/msys64/mingw64/bin/g++.exe \
  -DCMAKE_MAKE_PROGRAM=/c/msys64/mingw64/bin/mingw32-make.exe \
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5

mingw32-make -j2     # builds BOTH Misc.ofx (~170 MB) and CImg.ofx (~60 MB)
```

> **CMake error about CMAKE_SYSTEM_PROCESSOR?** On recent MSYS2 cmake builds `CMAKE_SYSTEM_PROCESSOR` is empty even when targeting x86_64 (`CMAKE_SIZEOF_VOID_P=8`). The bare `if(${CMAKE_SYSTEM_PROCESSOR} STREQUAL "x86_64")` parses as `if(STREQUAL "x86_64")` → cmake error. **Quoting alone isn't enough** — `if("" STREQUAL "x86_64")` evaluates false, so `OFX_ARCH` silently stays `Win32` (wrong; the .ofx ends up under `Contents/Win64`). Each file has **three** `CMAKE_SYSTEM_PROCESSOR` checks (one per platform — MINGW / FreeBSD / Linux); edit the **first one**, inside the `if(MINGW)` block — `openfx-misc/CMakeLists.txt` (~line 528, first occurrence) AND `openfx-io/CMakeLists.txt` (~line 402, first occurrence). Change:
> ```cmake
> if(${CMAKE_SYSTEM_PROCESSOR} STREQUAL "x86_64")
> ```
> to:
> ```cmake
> if("${CMAKE_SYSTEM_PROCESSOR}" STREQUAL "x86_64" OR CMAKE_SIZEOF_VOID_P EQUAL 8)
> ```
> The `CMAKE_SIZEOF_VOID_P` fallback catches the empty-processor case.

> **CImg.h fetch fails or you get hundreds of `'cimg_library_suffixed' has not been declared` errors?**
> You're building against the wrong CImg version. The `mingw32-make CImg.h` step above pulls the exact commit `b33dcc8f9f1acf1f276ded92c04f8231f6c23fcd` (CImg 2.9.9) which openfx-misc requires; newer upstream CImg removed the private-namespace machinery this code depends on. If `make CImg.h` fails (e.g. curl TLS hiccup), download manually using the URLs in `CImg/Makefile` — never use CImg `master`.

> **`mingw32-make` exits with code 2 even when `Misc.ofx` built fine?**
> The CImg target is failing while Misc succeeded — usually because the
> CImg.h fetch above was skipped. Re-run the `mingw32-make CImg.h` step,
> then `mingw32-make -j2` again. Only treat this as harmless if you're
> intentionally skipping the community PyPlug pack (§7.5).

### openfx-io (Read, Write — EXR, PNG, FFmpeg, etc.)

```bash
cd $NATRON_ROOT
git clone https://github.com/NatronGitHub/openfx-io.git
cd openfx-io
git submodule update --init --recursive
mkdir build && cd build

cmake .. -G "MinGW Makefiles" \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_CXX_COMPILER=/c/msys64/mingw64/bin/g++.exe \
  -DCMAKE_MAKE_PROGRAM=/c/msys64/mingw64/bin/mingw32-make.exe \
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5

mingw32-make -j2
```

### Known patches for openfx-io

openfx-io has not been updated for OpenImageIO 3.x and FFmpeg 8.x. You will need these fixes:

**1. OIIO 3.x — ImageCache returns shared_ptr** (`OIIO/ReadOIIO.cpp`). Three separate edits in the same file — easy to miss any one of them:

- **1a.** Member type:
```cpp
// Change: ImageCache* _cache;
// To:     std::shared_ptr<ImageCache> _cache;
```

- **1b.** Local at `:3148`:
```cpp
// Change: ImageCache* sharedcache = ImageCache::create(true);
// To:     std::shared_ptr<ImageCache> sharedcache = ImageCache::create(true);
```

- **1c.** Constructor initializer list:
```cpp
// Change: , _cache(NULL)
// To:     , _cache(nullptr)
```

**2. OIIO 3.x — ImageIOParameterList removed** (`OIIO/ReadOIIO.cpp`):
```cpp
// Change: for (ImageIOParameterList::const_iterator p = ...
// To:     for (auto p = subImages[sIt].extra_attribs.cbegin(); p != ...
```

**3. OIIO 3.x — read_scanlines/read_tiles need subimage, miplevel** (`OIIO/ReadOIIO.cpp`):
```cpp
// Add subimage and miplevel (0) as the first two arguments:
// Change: img->read_scanlines(ybegin, yend, z, chbegin, chend, ...
// To:     img->read_scanlines(subImageIndex, 0, ybegin, yend, z, chbegin, chend, ...
// Same for read_tiles — add subImageIndex, 0 as first two args.
```

**3b. OIIO 3.x — colorspace hints use the built-in OCIO config's names** (`OIIO/ReadOIIO.cpp`, `guessColorspace`). Not a compile fix — a runtime one, but it lives in the same patch file. OIIO 3.x tags an 8-bit PNG/JPEG with `oiio:ColorSpace = "srgb_rec709_scene"` (the built-in OCIO config's canonical name; also `lin_rec709`, `g22_rec709`, …) where 2.x wrote `"sRGB"` / `"Linear"`. `guessColorspace` only understood the legacy hints, so the new name was written verbatim into the Read's input colorspace — and with Natron's classic configs (blender / nuke-default) that name does not exist, so every Read of an 8-bit file errored `Color space 'srgb_rec709_scene' could not be found` with a text field where the colorspace menu should be. The patch adds a `legacyColorSpaceHint()` table (OIIO 3 names → `sRGB` / `Linear` / `GammaCorrected`) applied when the active config doesn't know the raw name, adds the ACES texture-space names (`sRGB - Texture`, `srgb_rec709_scene`, `Utility - sRGB - Texture`) to the sRGB lookup, and — the safety net — re-guesses as an unlabelled file whenever a hint resolves to a name the config lacks, so the bit-depth default applies instead of an error. The same ACES texture names are added to `PNG/ReadPNG.cpp`'s two sRGB lookups (gamma-2.2 and sRGB-chunk branches), which otherwise fall through to an unknown name under an ACES config. And `IOSupport/GenericOCIO.cpp`'s "reset to the default colorspace" fallback (used whenever a name is not in the config: config change, user edit, unknown guess) used the `default` ROLE and, when a config lacked it, wrote the literal string `default` into the knob — every ACES 1.x/2.x cg/studio config lacks it, so Reads and Writes under those configs errored `Color space 'default' could not be found`; the output-space branch even ignored the name it had just computed. A `fallbackColorSpaceName()` helper now tries `default`, then `scene_linear`, then `reference`, then the first active colorspace, and leaves the knob alone if all fail. Finally (2026-09-09) a **synonym table** (`kColorSpaceSynonyms` / `resolveColorSpaceName()` in `GenericOCIO.cpp`): a project saved under one config carries that config's names (`sRGB` from nuke-default/blender, `sRGB - Texture` from ACES 1.x, `srgb_rec709_scene` from ACES 2 / OIIO 3, `Linear` vs `scene_linear`, `Rec709`, `Gamma2.2`, `Cineon`, …) and the plugin only validated the name on a user edit, so opening it under another config failed at render time with `Color space 'sRGB' could not be found`. Every read of the input/output name now goes through the resolver — an unknown name is replaced by the first member of its group the active config knows — and `changedParam` stores the resolved name whatever the change reason. Natron's side: `ReadNode::onKnobsLoaded()` fires the decoder's changedParam for `ocioInputSpace` once the project's values are in the knobs, so the menu shows the resolved name instead of a text field. And the root of the recurring `'default'` (2026-09-13): `canonicalizeColorSpace()` compared an UNKNOWN name's index (-1) with each role's index and, under a config lacking the `default` role (every ACES config), -1 == -1 returned the literal `default` — so the describe-time default of ReadPNG's colorspace knob (built from `"sRGB"`, not an ACES name) was `default`, and any Read whose guess did not apply rendered with it. Fixed: unknown names are never equated with a missing role; the describe-time `sRGB` lookup knows the ACES texture names; a stale `default` resolves to the config fallback; the knob defaults go through the resolver.

**4. OIIO 3.x — OIIO_NAMESPACE removed** (`OIIO/WriteOIIO.cpp`):
```cpp
// Change: OIIO_NAMESPACE::TypeDesc oiioBitDepth;
// To:     OIIO::TypeDesc oiioBitDepth;
```

**5. FFmpeg 8.x — pkt_duration renamed** (`FFmpeg/FFmpegFile.cpp`):
```cpp
// AVFrame::pkt_duration was renamed to AVFrame::duration in FFmpeg 8.
// Two occurrences in this file but on different objects:
//   decodedFrame->pkt_duration
//   avFrameOut->pkt_duration = avFrameIn->pkt_duration;
// Change every `->pkt_duration` to `->duration` — all of them refer to
// AVFrame fields, none refer to AVPacket.
```

**6. OpenImageIO_Util linking** (`cmake/Modules/FindOpenImageIO.cmake`):
```cmake
# After: set (OPENIMAGEIO_LIBRARIES ${OPENIMAGEIO_LIBRARY})
# Add:
find_library(OPENIMAGEIO_UTIL_LIBRARY NAMES OpenImageIO_Util HINTS ${OPENIMAGEIO_LIBRARY_DIRS})
if (OPENIMAGEIO_UTIL_LIBRARY)
    list(APPEND OPENIMAGEIO_LIBRARIES ${OPENIMAGEIO_UTIL_LIBRARY})
endif()
```

---

## 7. Install Plugins

> **nik-kit-natron (NikKit.ofx, added 2026-10-07):** the fork's testing ground for new tools, kept in a
> separate repo so this one stays uncluttered (OpenFX, so they run in any host); pinned by
> `NIK_KIT_REF` in `config.sh` and built like the other plugin repos (no patch). Menu group "Nik Kit";
> its `pyplugs/` are installed under `Plugins/PyPlugs/NikKit`. Repo: https://github.com/Niik-l/nik-kit-natron
>
> **SeExpr nodes (added 2026-10-07):** `SeExpr`, `SeExprSimple`, `SeNoise`, `SeGrain` are part of
> openfx-io and need the SeExpr 2.11 library at build time: `pacman -S mingw-w64-x86_64-seexpr` (in
> `00-deps.sh`). Our `patches/openfx-io.patch` also fixes upstream's CMake, which found the library but
> never linked it. 35 bundled PyPlugs (Copy_N, the lp_ keyers, ...) need these nodes; `07-verify.sh`
> now fails if any bundled PyPlug references a plugin the install lacks.
>
> **openfx-arena (Arena.ofx, added 2026-10-01):** ReadSVG, ReadPSD, ReadKrita, ReadCDR, ReadPDF, Text and
> the ImageMagick filters (Polar, Swirl, Sketch, ...). `tools/win-build` builds it like the other two plugins:
> deps `pacman -S mingw-w64-x86_64-{imagemagick,libzip,poppler,librevenge,libcdr,librsvg,pango,lcms2,fontconfig}`,
> pinned ref `OPENFX_ARENA_REF` in `config.sh`, `patches/openfx-arena.patch` (C++20 for MSYS2 poppler 26.x,
> quoted `CMAKE_SYSTEM_PROCESSOR`, link pangoft2 + libpoppler core + shlwapi), then `cmake .. -G "MinGW Makefiles"`
> and `mingw32-make` in `openfx-arena/build` -> `Arena.ofx` -> `Plugins/OFX/Natron/Arena.ofx.bundle/Contents/Win64/`.
> Its DLLs (ImageMagick, poppler, librsvg...) ride along with the bin/ DLL sweep; `etc/ImageMagick-7` is staged
> next to bin/. Not on Linux yet.

Copy the built `.ofx` files into Natron's plugin directory:

```bash
# Create plugin directories
NATRON_DIR="$NATRON_ROOT/Natron/build-qt6"
mkdir -p "$NATRON_DIR/Plugins/OFX/Natron/Misc.ofx.bundle/Contents/Win64"
mkdir -p "$NATRON_DIR/Plugins/OFX/Natron/CImg.ofx.bundle/Contents/Win64"
mkdir -p "$NATRON_DIR/Plugins/OFX/Natron/IO.ofx.bundle/Contents/Win64"

# Copy plugins
cp $NATRON_ROOT/openfx-misc/build/Misc.ofx \
   "$NATRON_DIR/Plugins/OFX/Natron/Misc.ofx.bundle/Contents/Win64/Misc.ofx"

cp $NATRON_ROOT/openfx-misc/build/CImg.ofx \
   "$NATRON_DIR/Plugins/OFX/Natron/CImg.ofx.bundle/Contents/Win64/CImg.ofx"

cp $NATRON_ROOT/openfx-io/build/IO.ofx \
   "$NATRON_DIR/Plugins/OFX/Natron/IO.ofx.bundle/Contents/Win64/IO.ofx"
```

> **Built-in PyPlugs:** Natron ships 10 built-in PyPlugs (AngleBlur, DropShadow, EdgeBlur, Fill, Glow, LightWrap, PIKColor, SplitAndJoin, ZMask, ZRemap) at `Gui/Resources/PyPlugs/`. The build's `App/CMakeLists.txt` includes a `POST_BUILD` step that copies them into `build-qt6/Plugins/PyPlugs/` automatically — no manual step needed.
>
> **The `'NoneType' object has no attribute 'setScriptName'` error** when instantiating a community PyPlug has two known causes:
> 1. **Built-in PyPlug missing** — community plugin called `createNode("fr.inria.<built-in name>")` and got `None`. Fixed automatically by the POST_BUILD step above; if it ever recurs, check `build-qt6/Plugins/PyPlugs/` for the source files.
> 2. **`CImg.ofx` missing** — community plugin called `createNode("eu.cimg.*" / "net.sf.cimg.*")` and got `None` because the CImg target was skipped in §6. Build CImg.ofx (the `mingw32-make CImg.h` step in §6) and install it via the `cp` line above.

---

## 7.5. Install Community PyPlugs (optional, ~296 nodes)

The [`NatronGitHub/natron-plugins`](https://github.com/NatronGitHub/natron-plugins) repo is the canonical community PyPlug collection. ~296 nodes across 18 categories (Lens flares, Edge tools, Mattes, Light wraps, etc.). Most VFX users expect these to be present.

> **Prerequisites:** `qtpy` (in §2's pacman list) and **`CImg.ofx`** (built + installed in §6 / §7). Many community PyPlugs — including `zDefocus` — depend on `eu.cimg.*` / `net.sf.cimg.*` nodes that ship in `CImg.ofx`. Without it those PyPlugs fail at instantiation with the misleading `'NoneType' object has no attribute 'setScriptName'` error (see §7 troubleshooting note).

```bash
# Clone alongside your Natron build
cd $NATRON_ROOT
git clone https://github.com/NatronGitHub/natron-plugins.git

# Copy into Natron's runtime plugin search path
mkdir -p Natron/build-qt6/Plugins/PyPlugs
cp -r natron-plugins/* Natron/build-qt6/Plugins/PyPlugs/
```

The plugins appear in the Tab menu under their respective category groups on next Natron launch. Requires `qtpy` (the Python Qt abstraction layer) to be installed — included in §2's pacman list.

---

## 8. Install OpenColorIO Configs (optional)

Natron uses OpenColorIO for color management. The default config presets (nuke-default, blender, natron) ship as a separate tarball. Without them, Natron launches fine — color knobs still work — but you'll see OCIO warnings and lose the named presets.

At runtime, Natron searches `<binary>/../Resources/OpenColorIO-Configs/` (see `Engine/Settings.cpp`). For a dev build run from `build-qt6/App/Natron.exe`, that resolves to `build-qt6/Resources/OpenColorIO-Configs/`.

```bash
cd $NATRON_ROOT/Natron
curl -L https://github.com/NatronGitHub/OpenColorIO-Configs/archive/Natron-v2.4.tar.gz \
  -o ocio-configs.tar.gz
tar xzf ocio-configs.tar.gz
mkdir -p build-qt6/Resources
mv OpenColorIO-Configs-Natron-v2.4 build-qt6/Resources/OpenColorIO-Configs
rm ocio-configs.tar.gz
```

> **Note:** If MSYS2's `curl` fails with a TLS or connection error, fall back to PowerShell `Invoke-WebRequest` or `git clone https://github.com/NatronGitHub/OpenColorIO-Configs.git`.

**Alternative — `OCIO` environment variable.** If you have a `config.ocio` elsewhere, set it before launching. Natron then lists it as the "Environment variable (OCIO)" entry in Preferences > Color Management and uses it by default; any other entry picked there overrides the variable for Natron only:
```bash
export OCIO=/path/to/your/config.ocio
./Natron.exe
```

---

## 9. Bundle DLLs and Python (standalone launch)

Natron needs MSYS2's DLLs and Python standard library to run. You can either launch from the MSYS2 terminal (step 9a) or bundle everything so it runs standalone from Windows Explorer (step 9b).

### 9a. Run from MSYS2 terminal (quick)

```bash
cd $NATRON_ROOT/Natron/build-qt6/App
export PATH="/c/msys64/mingw64/bin:$PATH"
./Natron.exe
```

### 9b. Bundle for standalone launch (double-click from Explorer)

After bundling, you can double-click `Natron.exe` from Windows Explorer without needing the MSYS2 terminal. Two ways to bundle the DLLs — **pick Option A if you want a lean bundle**, Option B if you want the easiest "just copy everything" approach.

#### Option A — Trace only required DLLs with `ntldd -R` (recommended, ~50-80 DLLs)

Walks Natron's actual dependency tree and copies only what's needed. Result is roughly 1/10 the size of Option B.

```bash
pacman -S mingw-w64-x86_64-ntldd
cd $NATRON_ROOT/Natron/build-qt6/App
ntldd -R Natron.exe | grep mingw64 | awk '{print $3}' | xargs -I {} cp {} .
```

Caveat: may miss DLLs loaded dynamically at runtime (Qt plugins, OCIO config plugins, OFX plugins). If launching fails with a missing-DLL error, copy the specific missing DLL by hand or fall back to Option B.

#### Option B — Copy all MSYS2 DLLs (brute-force, ~700 DLLs / ~1.5 GB)

Simplest and most reliable — no extra tooling, no risk of missing a dynamically-loaded dependency.

```bash
cd $NATRON_ROOT/Natron/build-qt6/App
cp /c/msys64/mingw64/bin/*.dll .
```

#### Common steps (both options)

```bash
# Qt6 platform plugin (required for windowing)
mkdir -p platforms
cp /c/msys64/mingw64/share/qt6/plugins/platforms/qwindows.dll platforms/
# Qt6 image-format plugins (JPEG/TIFF/WebP/SVG... for PySide6 scripts; Qt has only PNG built in).
# Needs mingw-w64-x86_64-qt6-imageformats and -qt6-svg installed.
mkdir -p imageformats
cp /c/msys64/mingw64/share/qt6/plugins/imageformats/*.dll imageformats/

# Python standard library (required for scripting)
# Check your Python version with: python3 --version
mkdir -p ../lib                                                  # build-qt6/lib doesn't exist yet
cp -r /c/msys64/mingw64/lib/python3.14 ../lib/python3.14
```

> **Note:** The Python version (3.14) may change when MSYS2 updates. Check with `python3 --version` and adjust the path accordingly.

### Verify it works:
1. **Python:** Open Script Editor, type `import NatronEngine; print(NatronEngine.natron.getNatronVersionString())`
2. **Nodes:** Press Tab in the node graph, type "Blur" — should find DirBlur, GodRays, etc.
3. **Read files:** Create a Read node and load an EXR or PNG image

> See `NODE_REGISTRY.md` for a full list of registered plugin IDs (including Dev nodes like ReadVDB, ParticleSolver, CyclesRender, etc.).

---

## 9c. Optional runtime environment variables

A few env vars are read at runtime — set them once in your shell profile or in Windows' permanent environment so Natron picks them up on every launch (including double-click from Explorer).

| Variable | Purpose | Example |
|----------|---------|---------|
| `OFX_PLUGIN_PATH` | Where Natron looks for OFX plugin bundles (`.ofx.bundle`). Use this if your plugins live outside the default `Plugins/OFX/Natron` install location. | `D:\my\OFX\Plugins` |
| `NATRON_RV_PATH` | Path to the RV / OpenRV executable. When set, every new WriteNode's "RV Executable" knob is pre-filled with this value, and the "Open in RV" button uses it as a runtime fallback when the knob is empty. | `C:\Program Files\RV\bin\rv.exe` |
| `OCIO` | Path to a `config.ocio` file. Becomes the default "Environment variable (OCIO)" entry in Preferences > Color Management (see step 8); a different entry chosen there wins over the variable. | `C:\colorpipe\aces\config.ocio` |

### Setting them permanently on Windows

Option A — GUI: Start menu → "environment" → "Edit environment variables for your account" → **New...** under **User variables** → enter Name + Value → OK.

Option B — `cmd.exe` one-liner:
```cmd
setx NATRON_RV_PATH "C:\Program Files\RV\bin\rv.exe"
setx OFX_PLUGIN_PATH "D:\my\OFX\Plugins"
```

Option C — PowerShell:
```powershell
[System.Environment]::SetEnvironmentVariable("NATRON_RV_PATH", "C:\Program Files\RV\bin\rv.exe", "User")
```

All three persist into your Windows user profile registry; new processes inherit them. Close + reopen any already-running shells/Natron for the change to take effect.

### Setting them per-session (Linux/macOS or MSYS2)

```bash
export OFX_PLUGIN_PATH="/path/to/ofx/plugins"
export NATRON_RV_PATH="/path/to/rv"
./Natron
```

Add the `export` lines to your `~/.bashrc` / `~/.zshrc` to make them persistent across sessions.

---

## 10. Enable Cycles Renderer (optional)

Natron includes an optional Cycles path tracer integration (the same renderer used by Blender). It's disabled by default.

### Install Cycles dependencies

```bash
pacman -S --noconfirm \
  mingw-w64-x86_64-embree \
  mingw-w64-x86_64-openimagedenoise \
  mingw-w64-x86_64-openpgl \
  mingw-w64-x86_64-opensubdiv \
  mingw-w64-x86_64-openvdb \
  mingw-w64-x86_64-pugixml \
  mingw-w64-x86_64-libepoxy
```

`mingw-w64-x86_64-openvdb` is required: Natron's `Engine/Dev/Cycles/` code calls `ccl::VDBImageLoader` unconditionally, so Cycles must be built **with** OpenVDB for the Natron link to succeed (see `WITH_CYCLES_OPENVDB` below).

### Build Cycles standalone

> **IMPORTANT — use the Niik-l cycles fork, not upstream.** Natron's
> `CyclesRenderer.cpp` hard-requires the deep-EXR output API
> (`session/deep_output_driver.h`, `Film::set_use_deep_output`,
> `Session::set_deep_output_driver`, …) which only exists on
> `Niik-l/cycles` branch **`feature/cycles-deep`** (= v5.0.0 + the deep
> port `787be0655` + the MinGW fixes below already committed). Cloning
> upstream `blender/cycles` at `v5.0.0` compiles Cycles fine but the
> Natron build then fails on the missing deep headers/symbols.

```bash
cd $NATRON_ROOT
git clone --branch feature/cycles-deep https://github.com/Niik-l/cycles.git
cd cycles

# The Natron MinGW patch (patches/cycles-mingw.patch) is already a COMMIT on
# feature/cycles-deep — do NOT git-apply it again. The two build-system
# tweaks below are still needed on a fresh clone:

# Patch 1 — FindTBB.cmake doesn't recognize MSYS2's libtbb12. The
# `find_library(TBB_LIBRARY ...)` block puts NAMES on its own line followed
# by `tbb` on the next, so the obvious one-line sed never matches. Match
# the `    tbb` line directly:
sed -i 's/^    tbb$/    tbb tbb12/' src/cmake/Modules/FindTBB.cmake

# Patch 2 — MinGW doesn't expose M_PI from <cmath> unless _USE_MATH_DEFINES
# is set first. Otherwise cycles/src/subd/dice.cpp (via OpenSubdiv headers)
# fails with `'M_PI' was not declared in this scope`. CRITICAL: the block
# must be inserted BEFORE `add_subdirectory(src)` (≈line 251) so the
# definition propagates to subdirectories. Appending with `cat >>` lands
# AFTER add_subdirectory(src) — silent no-op, build still dies at ~26%.
sed -i '/^add_subdirectory(src)/i\
# Niik-l fork: ensure MinGW exposes M_PI for OpenSubdiv-using sources.\
if(WIN32)\
  add_compile_definitions(_USE_MATH_DEFINES)\
endif()\
' CMakeLists.txt

# (tools/win-build/02-patch.sh applies all of the above with content-sentinel
# checks — safe to run on either the fork branch or upstream v5.0.0.)

mkdir build && cd build
cmake .. -G "MinGW Makefiles" \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DWITH_CYCLES_STANDALONE=ON \
  -DWITH_CYCLES_STANDALONE_GUI=OFF \
  -DWITH_CYCLES_USD=OFF \
  -DWITH_USD=OFF \
  -DWITH_CYCLES_OSL=OFF \
  -DWITH_CYCLES_DEVICE_CUDA=OFF \
  -DWITH_CYCLES_DEVICE_OPTIX=OFF \
  -DWITH_CYCLES_DEVICE_HIP=OFF \
  -DWITH_CYCLES_DEVICE_ONEAPI=OFF \
  -DWITH_CYCLES_EMBREE=ON \
  -DWITH_CYCLES_OPENIMAGEDENOISE=ON \
  -DWITH_CYCLES_OPENCOLORIO=ON \
  -DWITH_CYCLES_OPENSUBDIV=ON \
  -DWITH_CYCLES_OPENVDB=ON \
  -DWITH_CYCLES_ALEMBIC=OFF \
  -DWITH_CYCLES_LOGGING=OFF \
  -DWITH_LIBS_PRECOMPILED=OFF \
  -DTBB_ROOT_DIR=/c/msys64/mingw64

mingw32-make -j2
```

> **Why `WITH_CYCLES_OPENVDB=ON`:** Natron's `Engine/Dev/Cycles/CyclesRenderer.cpp` calls `ccl::VDBImageLoader` without `#ifdef` guards (used by ReadVDB → CyclesRender for fire/smoke volumes). Building Cycles with `WITH_CYCLES_OPENVDB=OFF` produces a Cycles library that's missing the symbol, and the subsequent Natron link will fail with `undefined reference to ccl::VDBImageLoader::VDBImageLoader(...)`. Worse, the linker deletes the previous working `Natron.exe` before failing, leaving no binary. Keep `NanoVDB` at its default `ON` — disabling it independently of OpenVDB breaks `cycles/src/util/nanovdb.cpp`.

> **OpenImageDenoise runtime gotcha:** MSYS2 ships the OIDN CPU device module as `libOpenImageDenoise_device_cpu.dll` (lib-prefixed), but the OIDN core loads device modules at runtime by the **un-prefixed** name. If only the lib-prefixed file is present next to `Natron.exe` (or on PATH), Cycles denoising fails at render time with `unsupported device type: CPU`. Fix: copy the module un-prefixed alongside the core DLL — `cp /mingw64/bin/libOpenImageDenoise_device_cpu.dll <dest>/OpenImageDenoise_device_cpu.dll`. `tools/win-build/06-install.sh` does this automatically when staging App/ and Renderer/.

### Rebuild Natron with Cycles enabled

Go back to your Natron build directory and reconfigure:

```bash
cd $NATRON_ROOT/Natron/build-qt6

cmake .. -G "MinGW Makefiles" \
  -DNATRON_CYCLES=ON \
  -DNATRON_CYCLES_DIR=$NATRON_ROOT/cycles \
  -DNATRON_CYCLES_BUILD_DIR=$NATRON_ROOT/cycles/build

mingw32-make -j2
```

The **CyclesRender** node will now appear in the 3D menu group. Connect Scene3D + Camera3D to it for path-traced output.

> **Note:** If enabling Cycles for the first time on an existing build, you may need to clear the AUTOMOC cache:
> `rm -rf Engine/NatronEngine_autogen && cmake .. -G "MinGW Makefiles"` then rebuild.

---

### Optional — NVIDIA GPU rendering in Cycles (CUDA)

The Cycles build above is **CPU-only** (`WITH_CYCLES_DEVICE_CUDA=OFF`). CyclesRender,
RenderPass and CyclesRenderSettings still show a **Device** knob; with a CPU-only Cycles,
Device = GPU (CUDA) falls back to the CPU and shows a warning. (LensDefocus / DeepDefocus
Device = GPU is unrelated: it uses wgpu like FastVolumeRender and needs nothing here.)

To render on NVIDIA cards, build Cycles with the CUDA device and precompiled kernels:

- **Build machine only:** the CUDA Toolkit 13.x and Visual Studio 2022's C++ tools. nvcc
  compiles the GPU kernels with `cl.exe`; everything else stays MinGW. Users need no CUDA
  install, only an **NVIDIA driver 580 or newer** (the driver is loaded at runtime via cuew).
- **Cycles cmake flags**, replacing the `OFF` above:
  ```bash
  -DWITH_CYCLES_DEVICE_CUDA=ON -DWITH_CUDA_DYNLOAD=ON -DWITH_CYCLES_CUDA_BINARIES=ON   -DCYCLES_CUDA_BINARIES_ARCH="sm_75;sm_86;sm_89;sm_120;compute_75"
  ```
  That covers GTX 16 / RTX 20 (sm_75), RTX 30 (sm_86), RTX 40 (sm_89) and RTX 50 (sm_120),
  about 21 minutes of kernel compiles. CUDA 13 cannot build `sm_50`..`sm_70` (GTX 900 / 1000,
  Volta): those cards stay on the CPU. The `compute_75` PTX only helps cards newer than the
  list, and only with a driver at least as new as the toolkit.
- **Ship the kernels:** copy `kernel_*.zst` from the Cycles build into a `lib/` folder next to
  BOTH executables (`build-qt6/App/lib/`, `build-qt6/Renderer/lib/`; `bin/lib/` in the
  portable package). Cycles looks there at runtime.

> **Automated builds:** `WITH_CUDA=1` in `tools/win-build/config.sh` does all of the above
> (`03-cycles.sh` configures and compiles the kernels, `06-install.sh` stages them); `CUDA_DIR`,
> `VCVARS` and `CUDA_ARCHS` are documented in `tools/win-build/README.md`. As of 2026-10-24
> the pieces were verified by hand on an RTX 2080, but a full `build-all.sh` with `WITH_CUDA=1`
> has not been run yet: rehearse it before cutting the first GPU-enabled release. The Linux CI
> stays CPU-only (its build image has no CUDA toolkit).

## 11. Cleanup — what you can delete

In this manual flow the app **lives in `build-qt6/`** — DLLs were bundled there in §9b, so `build-qt6/App/Natron.exe` *is* your runnable Natron. Do **not** delete `build-qt6/`.

You *can* delete the sibling source repos once everything is built (~2 GB):

```bash
rm -rf cycles openfx-misc openfx-io natron-plugins
```

Their outputs are already installed inside `build-qt6/`'s `Plugins/` tree.

> The `tools/win-build/` automated script flow instead stages a **separate, relocatable `Natron-install/`** folder via `06-install.sh` — there the cleanup story is the opposite: `Natron-install/` is fully self-contained (binaries, DLLs, Python stdlib, OFX plugins, PyPlugs, OCIO configs are all copies), so **everything else can go**, including the `Natron/` clone and its `build-qt6/`. Run `./08-cleanup.sh` (optional, prompts first, `--yes` to skip the prompt) to delete `Natron/ cycles/ openfx-misc/ openfx-io/ natron-plugins/` and reclaim ~10 GB — a verified-looking install must exist or it refuses. Launch the app from `Natron-install/App/Natron.exe` (not `build-qt6/App/` — that one only runs from a MINGW64 shell). Rebuilding later means re-running `./build-all.sh` from scratch (~40 min).

---

## Troubleshooting

### GCC 15 + Eigen linker errors (undefined reference to `evaluator_base`, `triangular_assignment_loop`, etc.)

GCC 15 changed how it handles C++ template instantiation at `-O2`, which breaks Eigen (the linear algebra library used by libmv, ceres, and the Tracker). This causes hundreds of `undefined reference` linker errors.

**This is already fixed in the repo** — `libs/libmv/CMakeLists.txt`, `libs/ceres/CMakeLists.txt`, and `Engine/CMakeLists.txt` apply `-O1` to Eigen-consuming targets when GCC >= 15 is detected. If you see these errors on a fresh build, make sure you have the latest code.

### Tests / NatronRenderer fail to link

The test suite (`Tests.exe`) can hit the GCC 15 / Eigen issue described above. Disable tests:
```bash
cmake .. -DNATRON_BUILD_TESTS=OFF
```
This only affects the test binary — the main `Natron.exe` is unaffected.

`NatronRenderer.exe` can fail to link for **two** different reasons. Diagnose by the missing-symbol name:

- **`ccl::VDBImageLoader::VDBImageLoader(...)`** — Cycles was built without OpenVDB. See step 10: `WITH_CYCLES_OPENVDB` must be `ON` for the Natron link to succeed.
- **Eigen symbols (`evaluator_base`, `triangular_assignment_loop`, etc.)** — same GCC 15 / Eigen issue as `Tests.exe`. Should already be patched in the repo.

After fixing either, retest with:
```bash
mingw32-make NatronRenderer -j2
```

### "Failed to import qtpy.QtCore" / "Failed to import qtpy.QtGui" at startup

The error log shows these on Natron launch. Upstream Natron does `import qtpy` during Python init — required for PyPlug scripting. **Three** possible causes (check in this order):

1. **PySide6 `.pyd` extension modules can't find Qt6 DLLs.** Most common on dev builds running from `build-qt6/App/`. Since Python 3.8, `PATH` is ignored when resolving a `.pyd`'s dependent DLLs — they must sit next to the running `.exe`. The actual underlying error is `ImportError: DLL load failed while importing QtGui`, but qtpy hides that behind the friendlier "Failed to import qtpy.QtCore" message. **Fix:** complete §9b (bundle DLLs into the binary's directory). For `App/Natron.exe`, bundle into `App/`. For standalone `NatronRenderer.exe`, also bundle the DLLs into `Renderer/`.

2. **qtpy not installed.** `pacman -S mingw-w64-x86_64-python-qtpy`. Lives in MSYS2's system site-packages, which Natron leaves on `sys.path` (only user site-packages are disabled). Verify with:
   ```bash
   /c/msys64/mingw64/bin/python3.exe -c "import qtpy; print(qtpy.__version__)"
   # → prints a version string (e.g. 2.4.x)
   ```

3. **QT_API mismatch.** Our `AppManager::initPython()` gates `QT_API` on `QT_VERSION` so Qt6 builds get `pyside6` and Qt5 builds get `pyside2`. If you've inherited a pre-fix Natron build that hardcodes `pyside2` on Qt6, the symptom is this same error. Confirm by grepping `AppManager.cpp` for the `qputenv("QT_API", ...)` call.

> **Implementation note:** `qputenv("QT_API", ...)` runs at the *end* of `initPython()`, after the interpreter is already initialized. Python snapshots `os.environ` at startup, so a later `qputenv` may not reach the `os.environ` that qtpy reads. It happens to resolve in practice (qtpy reads the live env on import), but setting `QT_API` in the *process* environment before launch (or earlier in `initPython` before `Py_Initialize`) would be more robust. Not yet patched — file an issue if you hit this.

### Harmless build warning: `wmain` missing declaration

```
App/NatronApp_main.cpp:65:5: warning: no previous declaration for 'int wmain(int, wchar_t**)' [-Wmissing-declarations]
```

Cosmetic. `wmain` is the wide-char entry point; the warning is GCC asking for a forward declaration. Doesn't affect the build or runtime.

### Harmless runtime warning: `Fontconfig: Cannot load default config file`

```
Fontconfig: Cannot load default config file: No such file: (null)
```

Cosmetic. The bundle doesn't ship a `Resources/etc/fonts` Fontconfig config, so Fontconfig falls back to system fonts on Windows. Non-fatal — the GUI renders normally. (Distinct from the *fatal* `libfontconfig-1.dll was not found` below, which is a missing-DLL error.)

### "cmake: command not found" or "mingw32-make: command not found"

You opened the wrong MSYS2 terminal. Make sure you're using **"MSYS2 MINGW64"** (not plain "MSYS2"). The prompt should show `MINGW64`, not `MSYS`:
```
user@host MINGW64 ~    <-- correct
user@host MSYS ~       <-- wrong
```

### Cycles build: `moc_CyclesRender.cpp: No such file or directory`

AUTOMOC hasn't generated the MOC file for CyclesRender. Clear the autogen cache and reconfigure:
```bash
rm -rf Engine/NatronEngine_autogen
cmake .. -DNATRON_BUILD_TESTS=OFF -DNATRON_CYCLES=ON \
  -DNATRON_CYCLES_DIR=/path/to/cycles \
  -DNATRON_CYCLES_BUILD_DIR=/path/to/cycles/build
mingw32-make -j2
```

### "libfontconfig-1.dll was not found" (or other DLL errors on double-click)
The MSYS2 DLLs aren't bundled with the exe. Either launch from the MSYS2 terminal (step 9a) or bundle the DLLs (step 9b).

### `Natron.exe` / `NatronRenderer.exe` exits at startup (`0xc0000135` or `0xc0000139` / exit 127)
**Both codes mean the MSYS2 install is in a partially-upgraded, internally-inconsistent state** —
some package was upgraded on its own (a `pacman -S <pkg>` *without* a preceding full `-Syu`),
leaving it incompatible with the not-upgraded rest of the system. Two faces of the same bug:
- **`0xc0000135` = STATUS_DLL_NOT_FOUND.** A version-stamped DLL the chain wants is gone — e.g.
  `libheif.dll` was built against `libopenjph-0.27.dll` but `openjph` got bumped to `0.28`
  alone, so the exact-named `libopenjph-0.27.dll` no longer exists.
- **`0xc0000139` = STATUS_ENTRYPOINT_NOT_FOUND.** The DLL is present but missing a *function* a
  newer consumer expects — e.g. `libheif 1.23` needs a symbol from `libde265 1.1`, but only
  `libde265 1.0` is installed.

`libheif` is pulled in transitively via OpenImageIO, so this stops the GUI **and** the renderer.
`ldd ./Natron.exe` shows nothing wrong (it only walks *direct* imports and can't see missing
*symbols* at all). To find the missing-DLL case, use the recursive walker and filter out the
`ext-ms-*` / `api-ms-*` Windows API-set stubs (those always say "not found" but are OS-resolved):
```bash
export PATH="/c/msys64/mingw64/bin:$PATH"
ntldd -R ./Natron.exe | grep -i "not found" | grep -viE "ext-ms-|api-ms-"
# missing-DLL case prints e.g.  libopenjph-0.27.dll => not found
# entrypoint case prints nothing here — the DLL is present, only a symbol is absent
```

**Proper fix — one full sync, never a single-package install.** MSYS2 is rolling-release and
unsupported for partial upgrades; the only correct repair is to bring everything to one coherent
snapshot. Close **all** MSYS2 processes first (Natron, gdb, every MINGW64 shell), then in a fresh
MINGW64 terminal:
```bash
pacman -Syu      # may say to close the terminal and re-run; repeat until "nothing to do"
```
After it, check what actually changed — `grep "$(date +%Y-%m-%d)" /c/msys64/var/log/pacman.log | grep upgraded`.
A Natron **rebuild is only needed if something Natron links against moved** — `qt6-base`, the
`gcc` compiler, `OpenImageIO`, `OpenColorIO`, `OpenEXR`/`Imath`, `boost`, or `Python`. If only
runtime/transitive libs bumped (codecs, `libstdc++` minor, fonts, QML), the existing binary just
loads the updated DLLs — relaunch, no rebuild.

> **Do NOT "fix" this with `pacman -S mingw-w64-x86_64-<pkg>`.** That's another partial upgrade —
> it can turn a `0xc0000135` into a harder `0xc0000139` by pulling a newer package whose own deps
> are now stale. (Learned the hard way: a lone `pacman -S openjph` caused the first error, and a
> lone `pacman -S libheif` to "fix" it caused the second. `pacman -Syu` resolved both.)

**Stopgap only** (to open the app *once* for a quick test before you can run `-Syu`) — alias the
installed DLL under the missing name. Works *only* for the missing-DLL (`0xc0000135`) case and
only if the soname bump is ABI-compatible:
```bash
cp /c/msys64/mingw64/bin/libopenjph-0.28.dll /c/msys64/mingw64/bin/libopenjph-0.27.dll
```
Delete the alias (`rm /c/msys64/mingw64/bin/libopenjph-0.27.dll`) and run the real `-Syu` after.

### "Failed to import encodings module" on launch
Python's standard library isn't bundled. Copy it with:
```bash
mkdir -p $NATRON_ROOT/Natron/build-qt6/lib
cp -r /c/msys64/mingw64/lib/python3.14 $NATRON_ROOT/Natron/build-qt6/lib/python3.14
```

### "Could not find a decoder to read exr file format"
The OFX IO plugin isn't installed. Follow step 7 above.

### No Blur/Merge nodes in the menu
The OFX Misc plugin isn't installed. Follow step 7 above.

### Shiboken fails with "mm_malloc.h file not found"
`LLVM_INSTALL_DIR` is not set. Run:
```bash
export LLVM_INSTALL_DIR=C:/msys64/mingw64
```

### Shiboken fails with "Strawberry" in the error path
Strawberry Perl's GCC is conflicting with MSYS2's. Fix:
```bash
export PATH="/c/msys64/mingw64/bin:$PATH"
```
Make sure MSYS2's bin comes FIRST in PATH, before Strawberry.

### CMake says "Python minor version is not compatible"
CMake found a different Python (e.g. Python 3.12 from a standalone install). Fix by specifying the MSYS2 Python explicitly:
```bash
-DPython3_EXECUTABLE=/c/msys64/mingw64/bin/python3.exe
-DPython_EXECUTABLE=/c/msys64/mingw64/bin/python3.exe
-DPython3_ROOT_DIR=/c/msys64/mingw64
-DPython_ROOT_DIR=/c/msys64/mingw64
```

### Natron runs but is extremely slow (10x slower than expected)

Check your C++ optimization flags:
```bash
grep "CMAKE_CXX_FLAGS_RELWITHDEBINFO" build-qt6/CMakeCache.txt
```
If it shows an empty string, optimization was lost. Fix by reconfiguring:
```bash
cmake .. -DCMAKE_CXX_FLAGS_RELWITHDEBINFO="-O2 -g -DNDEBUG"
mingw32-make clean && mingw32-make -j2
```
This can happen if you previously set custom `CMAKE_CXX_FLAGS_*` and then removed them — CMake caches the empty value.

### moc crashes with exit code 0xC0000005
Parallel build race condition. Try:
```bash
mingw32-make -j2  # usually works (recommended)
mingw32-make -j1  # single-threaded fallback, slower but always reliable
```
Note: `-j4` or higher generally works fine for the main Natron build on 16GB+ machines, but can cause issues during the autogen/moc phase.

---

## Linux Build (GitHub Actions)

Linux is built on GitHub's hosted runners, not by hand. Two workflows, both manual
(Actions tab → workflow → **Run workflow**; after pushing a fix start a **new** run — *Re-run
jobs* replays the old commit). Inputs on both: `cycles` (default on), `fastvolume` (default on),
`build_type` (default `RelWithDebInfo`).

| Workflow | Builds in | Result runs on | Use it for |
|---|---|---|---|
| **Linux Portable** (`linux-portable.yml`) | ASWF VFX Reference Platform image (Rocky Linux 8, glibc 2.28) | **Verified** (CI matrix, run 35522010097, 2026-09-20): Rocky 8 and 9, AlmaLinux 9, Fedora 44, Ubuntu 22.04 and 24.04, Debian 12, Arch, openSUSE Leap 15.6. Expected: anything else with glibc ≥ 2.28 (RHEL 8+, Ubuntu 20.04+, Debian 11+). | **Distribution.** The AppImage to give people. |
| **Linux Build** (`linux-build.yml`) | `fedora:44` container, Fedora's packages | Fedora 44 only (tarball) | A fast Fedora-native build with the newest Qt/Python; CI sanity check |

**Both build the same thing:** Natron, NatronRenderer and natron-python with Cycles,
FastVolumeRender and everything under `Engine/Dev`; plus `Misc.ofx`, `CImg.ofx` and `IO.ofx`
at the commits pinned in `tools/win-build/config.sh`, with the same `tools/win-build/patches/`.
Cycles is the `Niik-l/cycles` `feature/cycles-deep` branch, built with the same flags as
`03-cycles.sh`. Both mirror the `tools/win-build/` phases (Cycles → Natron → OFX plugins →
install layout); the portable one uses the shared scripts `tools/linux/build-plugins.sh`,
`tools/linux/package.sh` and `tools/appimage/build-appimage.sh`.

**Downloads (run page → Artifacts):**
- `Natron-<name>-AppImage` (portable only) — the AppImage plus a `.glibc.txt` naming the
  minimum glibc. Download, `chmod +x`, run. Kept 14 days. This is where the AppImage for a
  numbered release comes from (below); there is no rolling nightly release. The GPU test
  container (`tools/linux/gpu-test`, built by the **GPU Test Image** workflow to
  `ghcr.io/niik-l/natron-gpu-test`) fetches the latest numbered release's AppImage.
- `Natron-<name>` — the stripped install tree as a tarball, same layout as `06-install.sh`:
  `bin/` (Natron, NatronRenderer, natron-python),
  `Plugins/OFX/Natron/*.ofx.bundle/Contents/Linux-x86-64/`, `Plugins/PyPlugs/`
  (built-in + community), `Resources/OpenColorIO-Configs/`. Needs the build distro's
  libraries. Kept 14 days.
- `…-debug-symbols` — the stripped debug info as `.debug` files (gnu-debuglink), for
  symbolicating crash backtraces: put `Natron.debug` next to `usr/bin/Natron` in the
  extracted AppImage and run under gdb. Kept 7 days.
- `logs-<name>` — configure/build/plugin logs, `CMakeCache.txt`, and (portable) the
  dependency build logs under `deps-logs/`.

The portable workflow ends with an **AppImage test matrix** (`tools/linux/appimage-test.sh`)
that unpacks the AppImage on bare containers of Rocky 8 and 9, AlmaLinux 9, Fedora 44,
Ubuntu 22.04 and 24.04, Debian 12, Arch and openSUSE Leap 15.6, each with only a desktop
baseline installed. Per distro it checks that every bundled binary resolves, that a headless
`Natron --version` exits normally, and that the full GUI comes up under Xvfb on Mesa's
software GL; a screenshot and the logs (plus a gdb backtrace on a crash) are uploaded as
`appimage-test-<distro>`, and the run summary shows one table per distro. This proves the
packaging, not the GPU path: FastVolumeRender needs a Vulkan driver at runtime, and Cycles
GPU rendering needs the vendor driver, so a real-hardware test is still needed for those.
The Fedora workflow only starts Natron headless from its build tree.

**Cutting a numbered release with Linux included.** Releases are numbered and carry both
platforms, built from the same commit; there is no Linux nightly. Run **Linux Portable** on
the release commit (the one the Windows package is built from), wait for the green run, then
attach that run's AppImage, `.glibc.txt` and debug-symbols tarball to the numbered release:
`gh release upload natron-2.6-<date> Natron-2.6-linux-x86_64.AppImage ...`.
`https://github.com/Niik-l/Natron/releases/latest/download/Natron-2.6-linux-x86_64.AppImage`
then always points at the current release.

### Linux Portable (recommended)

Runs inside `aswf/ci-vfxall:2026-clang19.6` (VFX Reference Platform CY2026, pinned to its
2026-08-31 build): Rocky Linux 8, glibc 2.28, GCC 14.2, CMake 4.0, Python 3.13, Qt / PySide6 /
Shiboken6 6.8.3, OIIO 3.1, OCIO 2.5, OpenEXR 3.4, OpenVDB 13, Embree 4.2, OIDN 2.5,
OpenSubdiv 3.7, oneTBB, Boost 1.88, Alembic, Ceres — all under `/usr/local`.

Added on top of the image (built from source into `/usr/local`, staged under `extra-deps/`
and cached per image tag + `DEPS_KEY`, so only the first run pays for them): NanoVDB
headers for OpenVDB 13.0.0, OpenPGL v0.7.1, x264 (stable), x265 4.1, FFmpeg n8.0.3
(`--enable-gpl --enable-libx264 --enable-libx265`); OpenJPEG/WebP from Rocky;
qtpy/packaging/patchelf via pip; wgpu-native v27.0.4.0. The image is ~5 GB compressed, so
the job frees runner disk space and runs the image as a long-lived container (`docker exec`
per step) instead of via `container:`.

Differences from the Windows build: no native Wayland GL context (Qt's xcb plugin is what the
AppImage ships, so Wayland desktops run it through XWayland; `useWaylandGLContext()` in
`AppManagerPrivate.cpp` keeps such a build on GLX even though `WAYLAND_DISPLAY` is set); SeExpr omitted.

### Linux Build (Fedora)

Built against (2026-09-18): GCC 16.2.1, CMake 4.3.0, Python 3.14.7, Qt / PySide6 / Shiboken6
6.11.2, OpenVDB from Fedora + matching NanoVDB headers, wgpu-native v27.0.4.0. Its FFmpeg
is Fedora's `-free` build (no H.264/H.265 *encoding*); SeExpr omitted. The tarball links
Fedora's shared libraries, so it runs on Fedora 44 only. It no longer produces an AppImage:
the Fedora-built one needed glibc 2.43 and crashed inside the loader on Arch, and the
portable AppImage supersedes it.

### Linux-specific gotchas (all handled by the workflows)

| Symptom | Cause | Fix |
|---|---|---|
| Cycles configure: `'PYTHON_VERSION=3.11' not found` | `WITH_CYCLES_HYDRA_RENDER_DELEGATE` defaults ON and forces `WITH_USD` back on, which wants Python 3.11. Windows skips that check. | `-DWITH_CYCLES_HYDRA_RENDER_DELEGATE=OFF` |
| Cycles configure: `Could NOT find NanoVDB` | Fedora's `openvdb-devel` doesn't ship the header-only NanoVDB (MSYS2's does) | Download `nanovdb/` headers from the OpenVDB release matching Fedora's version |
| Qt errors in `qvariant.h` / `qtextstream.h` (`Status`, `Bool`) | Xlib `#define`s `Status` and `Bool`; X11 was included before Qt in `OSGLContext_x11.cpp` | Include Natron/Qt headers before X11 (fixed in source) |
| Natron link: `tbb12` not found | MSYS2 names TBB `tbb12`; Fedora names it `tbb` | `-DTBB_LIB=/usr/lib64/libtbb.so` |
| openfx-io: `'byte' is not a member of 'std'` | openfx-io forces C++14 when it detects OIIO ≥ 2.3; OIIO 3 needs C++17. MSYS2's find module doesn't report the version, so Windows never hit it | Switch that `CMAKE_CXX_STANDARD` line to 17 after patching |
| openfx-io: `GL/glu.h: No such file` | GLU is a separate Fedora package | `mesa-libGLU-devel` |
| **Portable:** `Knob.cpp: 'PyRun_String' was not declared` | The ASWF PySide6/Shiboken6 are abi3 builds and export `-DPy_LIMITED_API`, which hides `PyRun_String` | `#undef Py_LIMITED_API` before `Python.h`, as `AppManager.cpp` already did (fixed in source) |
| **Portable:** Qt `Status`/`Bool` errors from `OSGLContext_wayland.cpp` | Rocky 8's EGL headers pull in Xlib | Natron/Qt headers before EGL (fixed in source) |
| **Portable:** `'PFNEGLGETDISPLAYPROC' does not name a type` | Rocky 8's EGL headers predate those typedefs | `-DCMAKE_DISABLE_FIND_PACKAGE_Wayland=TRUE` (XWayland covers it) |
| **Portable:** `App/Natron` link: `undefined reference to FT_Get_Paint` etc. | The image's Qt6Gui/HarfBuzz need FreeType 2.13 (in `/usr/local`, but with **no `freetype2.pc`**); Cairo's pkg-config chain pulled Rocky's FreeType 2.9 in by full path, and CMake's `pkgcfg_lib_Cairo_freetype` matched `/usr/lib64` first | Generate a `freetype2.pc` for the image's copy, put it first on `PKG_CONFIG_PATH`, and preset `pkgcfg_lib_Cairo_freetype` / `pkgcfg_lib_PKG_FONTCONFIG_freetype`; force-bundle FreeType + HarfBuzz into the AppImage (`FORCE_BUNDLE_LIBS`) since Rocky 8 hosts only have 2.9 |
| **Portable:** old system TBB | Rocky's `/usr/lib64/libtbb.so.2` sits next to the image's oneTBB | `-DTBB_ROOT_DIR=/usr/local` (Cycles), `-DTBB_LIB=/usr/local/lib/libtbb.so` (Natron) |
| **Portable:** x265 configure "incomplete, errors occurred" with no visible error | x265 sets `CMP0025`/`CMP0054` to OLD, which CMake 4 removed; CMake prints the error to stderr, *earlier* in the log than the tail | `sed` both to NEW before configuring |
| AppImage: `linuxdeploy` strip fails on `.relr.dyn` | Its bundled `strip` is too old for current libraries | `NO_STRIP=1` (everything is stripped beforehand) |
| AppImage: hooks never run | `linuxdeploy` makes `AppRun` a bare symlink to Natron | `--custom-apprun` with a launcher that sources `apprun-hooks/` |
| AppImage: `bash`/`awk` segfault (exit 139) during checks | An `LD_LIBRARY_PATH` hook pointed every child process at the bundled libraries | No `LD_LIBRARY_PATH`; `linuxdeploy` sets relative RPATHs on executables, `.ofx` plugins, Python modules and the OIDN module |
| AppImage test: `libOpenGL.so.0` / `libSM` / `libICE` / `fribidi` "not found" | These are on the AppImage excludelist (the host provides them); the bare test container lacked them | They belong in the test's desktop baseline, not in the AppImage |

---

## What This Build Includes

Versions below are the ones this doc was originally tested against. **Newer MSYS2 toolchain versions are known to work** — a fresh 2026-05-25 verification built cleanly on GCC 16.1.0 / Qt 6.11.0 / PySide6 6.11.0 / Python 3.14.5 / Boost 1.91.0 / OIIO 3.1.13 / OpenEXR 3.4.11 / FFmpeg 8.1.1. No patches needed beyond what's already documented here.

| Component | Version (originally tested) |
|-----------|---------|
| Natron | 2.6 |
| Qt | 6.10.1 |
| Python | 3.14.3 |
| PySide6 | 6.10.2 |
| Shiboken6 | 6.10.2 |
| Boost | 1.90 |
| Cairo | 1.18.4 |
| OpenImageIO | 3.1.11 |
| OpenEXR | 3.4.6 |
| FFmpeg | 7.x / 8.x (MSYS2 may ship either) |
| GCC | 15.2.0 |
| Eigen | 3.4.0 (bundled, upgraded from 3.3.7 for GCC 15 compat) |

---

## Technical Details

For a complete list of all code changes, API migrations, and architectural decisions,
see `MIGRATION_QT6_TRACKER.md` in the repository root.
