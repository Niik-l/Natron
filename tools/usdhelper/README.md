# usdhelper â€” OpenUSD (pxr) â†’ Natron neutral archive

Out-of-process OpenUSD importer for `ReadGeo`. It opens a USD stage with `pxr`,
composes references/payloads/variants, samples a time code, expands
`UsdGeomPointInstancer` into native instancer records, tessellates curves, and
writes a self-contained neutral archive that Natron reads into its
`GeoArchiveResult` contract. Natron never links `pxr`.

- Format spec: [`NEUTRAL-ARCHIVE.md`](NEUTRAL-ARCHIVE.md)
- Scope/roadmap: [`../../Engine/Dev/OPENUSD-SCOPE.md`](../../Engine/Dev/OPENUSD-SCOPE.md)

## Run

```powershell
# Development: Blender 5.2's bundled Python already ships pxr.
& "C:\Program Files\Blender Foundation\Blender 5.2\5.2\python\bin\python.exe" `
  usdhelper.py --input scene.usd --out scene.usdarc --report scene.report.json

# Production: any Python with the usd-core wheel (e.g. 3.14 cp314).
python usdhelper.py --input scene.usd --out scene.usdarc
```

Options: `--time <code>` (default: authored start / default), `--widths-scale`,
`--report <json>`, `--version`.

## Natron integration

The helper is **on by default** when a staged bundle exists. `06-install` stages
a self-contained CPython 3.14 embeddable + `usd-core` 26.11 wheel (plus the
optional NumPy wheel used to accelerate large meshes) at
`Natron-install/bin/usdhelper/` (the MSYS2 Python cannot load the MSVC wheel, so
the official embeddable runtime is shipped). `ReadGeo` discovers
`<exe>/../bin/usdhelper/{python/python.exe, usdhelper.py}` automatically - no
environment variables needed. `07-verify` runs `usdhelper --version` and a tiny
round-trip.

Environment overrides (development / custom builds):

```powershell
$env:NATRON_USD_OPENUSD = "1"   # force on; "0" forces tinyusdz
$env:NATRON_USD_HELPER_PY = "<python.exe>"
$env:NATRON_USD_HELPER_SCRIPT = "...\Natron\tools\usdhelper\usdhelper.py"
$env:NATRON_DEBUG_GEOIO = "1"   # optional: prints the helper's report
```

When neither the bundle nor the env vars are present (e.g. a dev `build-qt6`
tree), `ReadGeo` falls back to tinyusdz. The helper runs as a child process with
`PYTHONHOME`/`PYTHONPATH` cleared. The vendored runtime/wheel live in
`tools/usdhelper/vendor/` (gitignored); `06-install` skips the helper with a
warning when they are absent.

**Import Cameras / Import Lights** also go through the helper when it is
enabled: the archive carries full `cameras[]`/`lights[]` records (see
`NEUTRAL-ARCHIVE.md`) and `ReadGeo` reuses the already-written `.usdarc`, so the
buttons do not re-parse. tinyusdz remains the fallback.

The `.usdarc` is cached in `%TEMP%` keyed by the normalized absolute source path
(size/mtime) and a hash of the helper script content, so a **reload or reopen
skips the helper process** and the GUI and Renderer share the same cache
(copying an identical helper during install does not invalidate it). The cache
is bounded to ~4 GB (old `natron_usd_*.usdarc` files are evicted). The helper
wait pumps the GUI event loop and supports **Cancel**; a cancelled run deletes
its partial archive.

## Verification (2026-12-05)

Through Natron (helper enabled):

| Scene | Result |
|---|---|
| `usd_cube.*` fixtures | all static legs pass (17/18; only the anim leg fails â€” v1 is static) |
| `city` (PointInstancer) | `nodes=2 meshes=8`, `instancers=1`, `instances=40000`, info `USD` |
| `classroom` | `nodes=1869 meshes=894`; single `894 parts, 609142 verts` (incl. 112 curves) |
| `humanfemale` | `89 parts, 73664 verts` (exact match to Blender truth) |
| `city` (PointInstancer) | `8 meshes, 1 instancer / 40000 instances`; Cycles native instancing renders it â€” rig IoU 0.998â€“0.9998, EV Â±0.03, PSNR ~72 dB vs Blender |

## Performance (2026-12-06)

`4004MooreLane_Assembly.usda` (10.4M verts / 10.6M faces, 707 meshes, 1144
nodes, all left-handed):

- Helper: **129 s -> ~3.4 s Python / ~1.4–2.5 s native** standalone. NumPy makes pxr Vt arrays zero-copy;
  left-handed winding is reversed with a vectorized per-face permutation;
  buffers are written with `array` instead of `struct.pack`.
- Natron cold load: **~4 s** (helper + neutral parse); reload/reopen with
  the cached archive: **~0.6 s** (was 34 s when the helper re-ran).
- Multi-emit no longer bakes per frame (it re-transformed 10.4M vertices on
  every frame change); the SceneGraph pivot pass uses cached local AABBs
  instead of scanning every vertex per paint.
- Wire edges are built lazily (and skipped above a face budget). Meshes use the
  viewport's retained GPU mesh cache; above 2.5M triangles a compact
  vertex+index VBO path (positions/normals/indices) draws the **real geometry**
  (the temporary AABB proxy is gone). Set `NATRON_VP3D_NO_FASTPATH=1` to force
  the immediate-mode path (slow).
- USD loads show a cancellable progress panel that pumps the GUI while the
  helper runs and while the archive parses.

## Native helper — sole path (2026-12-08)

The C++ helper (`native/usdhelper_native.cpp`) links the `usd_ms.dll` shipped by
the usd-core wheel and is now the **only** import path; the Python helper script
(`usdhelper.py`) and the CPython-based fallback have been removed from staging
and from `ReadGeo`. Like Blender, `usd_ms.dll` still imports `python314.dll`
(a DLL dependency, not a running interpreter), so `bin/usdhelper/` ships
`usdhelper_native.exe`, `usd_ms.dll`, `python314.dll`, `tbb*`, `msvcp140` and the
`pxr/pluginfo` resources — but no `python.exe`/script is used.

Native coverage (v0.4.0): hierarchy, transforms, materials, UVs/vertex colors,
cameras, lights, **Catmull-Clark subdivision**, **curves** (4-sided tube,
radius cap, duplicate dedupe), **PointInstancer** (prototype bake + instance
transforms), **xform + mesh-point animation**, **per-frame subdivided animation**,
and **UsdSkel** (baked per frame via pxr `ComputeSkinnedPoints`, so skinned
assets deform correctly). PointInstancer/curve/animation no longer trigger a
fallback.

- Build: `powershell -File Natron/tools/usdhelper/native/build-msvc.ps1`
  (set `OPENUSD_SRC`/`TBB_INCLUDE` to reuse downloads). Output:
  `native/build/usdhelper_native.exe`. `06-install` stages it under
  `bin/usdhelper/`; `NATRON_USD_HELPER_NATIVE` overrides the path.
- Parity vs the old Python helper (byte-identical vertices/topology, diff 0
  except float epsilon): cubes (smooth/creased/`none`), a level-2 mesh with
  `faceVarying` UVs + `vertex` colors (98v/96f), `mr_elephant` (348 meshes /
  5.35M verts, via curves), and `PointInstancedMedCity` (8 proto meshes, 40k
  instances). Animation and skinning were validated structurally (anim ranges,
  per-frame arrays) and against pxr `ComputeSkinnedPoints` (skinned meshes,
  maxdiff 0).
- Note: `usd_ms.dll` resolves its plugin search path at DLL-load time, so
  `PXR_PLUGINPATH_NAME` must point at `python/Lib/site-packages/pxr/pluginfo`
  **before** the process starts. `ReadGeo`'s `runNativeHelper` sets it in the
  parent env; standalone runs must set it (and `ARCH_AVOID_JIT=1` to get a crash
  report instead of an OpenUSD `ArchDebuggerAttach` trap if plugins are missing).
- Skinned curves are tessellated but not skinned (only Mesh UsdSkel is baked).

## Subdivision surfaces (2026-12-08)

Meshes with `subdivisionScheme` = `catmullClark` (or `loop`) are refined
Catmull-Clark levels before export. `refineLevel` is not an authored USD
attribute, so the level is a loader choice: `NATRON_USD_SUBDIV_LEVEL` (default
1, capped at 3); `NATRON_USD_SUBDIV=0` disables refinement. Fully sharp creases
(`creaseSharpnesses >= 1`) use the sharp-edge (midpoint) and crease/corner
vertex rules; sub-1 semi-sharp creases are approximated as smooth, and
`NATRON_USD_SUBDIV_CREASES=0` ignores creases entirely. Per-corner UVs and
`displayColor` are refined bilinearly; left-handed winding is preserved.

Native implementation (`subdivOnce`). Meshes that are **both** animated and
subdivision-surface are refined **per frame** (the cage is sampled at each time,
then subdivided), so their `anim.points` carry refined vertex counts. The
earlier Python helper skipped point animation on subdivided meshes; native does
the correct per-frame refinement.

**Skinned subdivision surfaces use the correct deformer order: subdivide →
skin.** The unskinned cage is refined (positions + a dense per-joint weight
channel, same Catmull-Clark topology), each refined vertex keeps its top-4
subdivided influences, and LBS is applied to the refined vertices. Skinning the
cage then subdividing (the old order) makes each part's limit surface drift
relative to its neighbours and z-fight; that is why body/garment/shoe surfaces
previously separated and flickered under animation.

Refinement is skipped scene-wide when the summed catmullClark cage exceeds
`NATRON_USD_SUBDIV_MAX_CAGE` faces (default 2,000,000) so very dense scenes do
not explode in memory (e.g. the 8.9M-face `pavillon_barcelone` stays a cage,
while barbershop/elephant/classroom/Kitchen_set refine normally).

Note: the wheel's `usd_ms.dll` resolves its plugin search path at DLL-load time,
so `PXR_PLUGINPATH_NAME` must point at `python/Lib/site-packages/pxr/pluginfo`
**before** the helper process starts — both the C++ importer (`runNativeHelper`)
and the Python helper's `_try_native` set it in the parent env. Running the exe
standalone without that env var fails with "Failed to find the plugInfo.json …
for ArDefaultResolver" (OpenUSD traps into `ArchDebuggerAttach`).

## v1 limits

Xform and mesh-point animation are carried as time samples and evaluated
in-process by the neutral path (`evaluateUsdNeutralArchiveFrame`); verified
pixel-identical to the tinyusdz path on `usd_anim_cube.usda`. Not carried:
topology animation, `UsdSkel` skinning (rest pose), morph targets, animated
instancer transforms, deeper `UsdShade`. Native instancer data is parsed into
`GeoArchiveResult::instancers` and rendered with Cycles/Scanline/Viewport native
instancing.

Curves are approximated as 4-sided tubes. The authored `CurveWidths` are
clamped to half the median point spacing so exported hair/guide curves (wide
`width` on densely sampled points) no longer blow up into metre-scale blobs;
exact co-located duplicate curve prims (`/root/X/<Curve>` and an identical
`/root/X/X_0/<Curve>`, common in Sketchfab conversions) are collapsed so they
no longer double the tube geometry and z-fight.

Texture resolution: a package-relative `./textures/foo.png` that does not sit
beside the `.usdc` falls back to a basename search over the file's directory,
its ancestors' `textures/` folders, and `NATRON_USD_TEXTURE_PATH`
(`;`/`os.pathsep` separated). This avoids the magenta missing-texture color when
only the `.usdc` was copied out of a texture package.

Helper geometry: rig-widget proxies whose prim name starts with `WGT_` and
fog/atmosphere domain boxes named `*fog*` are skipped (they are authoring aids
that otherwise render as a scatter of overlapping shapes or a giant opaque
slab). Set `NATRON_USD_KEEP_GUIDES=1` to keep them.

## Material fixes (2026-12-06)

- Only a real `emissiveColor` value enables emission (a `None` from an
  unauthored/connected input previously produced white emission on every
  material â€” the "classroom renders white" bug).
- `GetConnectedSource()` is normalized to `UsdShade.Shader` (newer `pxr`
  returns a `ConnectableAPI`), restoring texture-map resolution.
- `inputs:normal` accepts only real normal-map filenames; classroom wires
  AO/albedo images there.
- The `.usdarc` cache key includes the helper script's size/mtime, so upgrading
  the helper invalidates stale archives.
