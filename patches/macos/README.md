# macOS patches

Two ways to get the macOS port.  They carry the same code; the branches are
authoritative and the series is the portable form.

## 1. Branches

| Repo | Branch | Base | Contents |
|---|---|---|---|
| `Niik-l/Natron` | `mac-port` | `RB-2.6` @ `8b19f59` | the whole port |
| `Niik-l/cycles` | `macos-debug` | `Niik-l/cycles` @ `6899775` | NanoVDB 32.x fix + `NATRON_DEEP_DEBUG` / `NATRON_GUIDING_DEBUG` reports |
| `alejandroua/openfx-misc` | `macos` | `NatronGitHub/openfx-misc` @ `0abd46b5` | link flags, no `-bundle` for CImg |
| `NatronGitHub/openfx-io` | `407918b0` | upstream, untouched | — |

The Cycles branch is what `tools/mac-build/03-cycles.sh` clones.  The NanoVDB
fix is required with NanoVDB ≥ 32 (`nanogrid.size()` was removed); the debug
reports are env-gated (`NATRON_DEEP_DEBUG=1`, `NATRON_GUIDING_DEBUG=1`) and are
the instrumentation used to verify deep output and path guiding.

## 2. Patch series (portable)

```
natron/       applies to RB-2.6 @ 8b19f59
cycles/       applies to Niik-l/cycles @ 6899775
openfx-misc/  applies to NatronGitHub/openfx-misc @ 0abd46b5
```

```sh
git switch -c mac-port 8b19f59
git am patches/macos/natron/*.patch
```

The series is a faithful export of the branch: the last commit rewrites this
directory only, and applying `natron/*.patch` in order onto `RB-2.6 @ 8b19f59`
reproduces the branch tree exactly (apart from `patches/` and `.gitignore`,
which the export excludes).  To refresh it:

```sh
git format-patch -o patches/macos/natron 8b19f59..HEAD -- ':(exclude)patches' ':(exclude).gitignore'
git -C ../cycles format-patch -o patches/macos/cycles 6899775..HEAD
git -C ../openfx-misc format-patch -o patches/macos/openfx-misc 0abd46b5..HEAD
```

## What the Natron series changes

- **Build fixes** — `glad`/`<OpenGL/gl3.h>` include order in `Global/GLIncludes.h`
  (without it every legacy entry point is silently skipped), `GLint
  internalformat` in the glad typedefs, `#ifdef NATRON_CYCLES` around
  `KnobPassTable` references and `CyclesRenderPass::refreshSettingsInfo`,
  Alembic guards in `ReadGeo` / `ReadAlembicArchive`, missing `bool` returns in
  `TraceMask.cpp`, `khrplatform.h` placement.
- **Core-profile viewers** — `Gui/GLCompat.{h,cpp}` emulates the fixed-function
  pipeline on macOS's 4.1 core context; the 2D viewer, 3D viewport, VR viewer
  and histogram shaders are ported to `#version 410 core`, and the app sets a
  global 4.1 core `QSurfaceFormat`.
- **wgpu-native / Cycles** — the `elseif(APPLE)` link path and dylib copies for
  SplatRender, FastVolumeRender and the LensDefocus GPU scatter; Cycles deep
  film refresh, OpenSubdiv and `set_use_guiding(true)`.
- **Runtime fixes** — bounded waits in `Engine/FileSystemModel.cpp` (the Read
  dialog hung for 46 s and looked like a crash), a Read-splat hint, test hooks.
- **Packaging** — `Global/MacBundlePaths.h`, `tools/macos-bundle.py`,
  `tools/macos-dmg.sh`, the `.icns` copy, `build-mac/` + `dist/` in `.gitignore`.

The build recipe itself lives in `tools/mac-build/`; see
[`tools/mac-build/README.md`](../../tools/mac-build/README.md).
