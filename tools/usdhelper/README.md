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

## Native helper (2026-12-07)

A small MSVC helper (`native/usdhelper_native.cpp`) links the `usd_ms.dll`
already shipped by the usd-core wheel. It handles static mesh scenes (hierarchy,
transforms, materials, UVs, vertex colors, cameras, lights) and writes the same
neutral archive. It exits with code 3 for PointInstancer, curves, skinning, or
animated xform/mesh data, and `ReadGeo` falls back to the Python helper.

- Build: `powershell -File Natron/tools/usdhelper/native/build-msvc.ps1`
  (set `OPENUSD_SRC` to an existing OpenUSD source tree and/or `TBB_INCLUDE`
  to skip the one-time downloads). Output: `native/build/usdhelper_native.exe`.
- `06-install` stages the exe plus the DLLs it needs under `bin/usdhelper/`;
  `NATRON_USD_HELPER_NATIVE` overrides the path.
- MooreLane parity: the native archive's buffer blob is byte-identical to the
  Python helper's, and nodes/meshes/materials/cameras/lights match. Native
  conversion is roughly 1.4–2.5 s cold (disk-bound on the 922 MB archive).
- Verified 2026-12-07: `usd_read_test` 18/18 (native static legs, Python fallback
  for the animated fixture); `4004MooreLane_Assembly.usda` (10.42M verts / 707
  meshes) and `Kitchen_set.usd` archives are SHA-256 identical native vs Python,
  and Natron loads the MooreLane archive through the native helper; classroom,
  city and humanfemale exit 3 and fall back to Python; `usd_camlight_test`
  DONE_OK.
- Note: when invoked standalone (outside Natron/the Python wrapper) the exe
  needs `PXR_PLUGINPATH_NAME` pointed at `python/Lib/site-packages/pxr/pluginfo`
  (or run it from the staged `bin/usdhelper` dir with that env set). Natron and
  `usdhelper.py` set it automatically.
- If the native helper is absent or returns a non-zero code, behavior is the
  previous Python-only path.

## v1 limits

Xform and mesh-point animation are carried as time samples and evaluated
in-process by the neutral path (`evaluateUsdNeutralArchiveFrame`); verified
pixel-identical to the tinyusdz path on `usd_anim_cube.usda`. Not carried:
topology animation, `UsdSkel` skinning (rest pose), morph targets, animated
instancer transforms, deeper `UsdShade`. Native instancer data is parsed into
`GeoArchiveResult::instancers` and rendered with Cycles/Scanline/Viewport native
instancing.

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
