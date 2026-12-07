# OpenUSD import scope (ReadGeo)

_Status: scope started 2026-12-05. Follow-up to the "OpenUSD decision (2026-12-05)" in
`RESEARCH_GAFFER_REUSE.md` (workspace root). This document scopes the work; it is not the
implementation. tinyusdz stays frozen as a legacy read-only bridge (see that decision)._

## 1. Decision summary

- **Backend:** OpenUSD (`pxr`) becomes the USD import engine for `ReadGeo`.
- **Delivery:** an **out-of-process pxr helper**. Natron never links `pxr`.
- **Helper runtime:** an **official CPython 3.14 embeddable** distribution plus the
  **`usd-core` wheel** (`usd_core-26.11-cp314-none-win_amd64.whl`, 13.7 MB). The MSYS2
  Python cannot load this MSVC wheel (it links `python314.dll`, MSYS2 ships
  `libpython3.14.dll`), hence the separate embeddable runtime.
- **Native helper (2026-12-07):** a small MSVC `usdhelper_native.exe` now links the
  wheel's `usd_ms.dll` and writes the same neutral archive for static mesh scenes
  (hierarchy, transforms, materials, UVs, cameras, lights). It exits 3 for instancers,
  curves, skinning, or animation so `ReadGeo` falls back to the Python helper. MooreLane
  buffer output is byte-identical to the Python helper. Build/stage notes are in
  `Natron/tools/usdhelper/README.md`.
  **Verified 2026-12-07:** `usd_read_test` 18/18 (native static legs, Python fallback for
  the animated fixture); `4004MooreLane_Assembly.usda` native vs Python `.usdarc`
  byte-identical (SHA-256 match, 922,818,770 bytes; Natron loads `707 parts, 10417179
  verts, 10619777 faces` through the native helper) and `Kitchen_set.usd` likewise;
  classroom, city and humanfemale exit 3 and fall back to Python as designed;
  `usd_camlight_test` DONE_OK (native archive carries 1 camera / 4 lights).
- **Output:** the helper emits a **neutral archive directly** against the
  `GeoArchiveResult` / `GeoArchiveFrameEval` contract (decided 2026-12-05). No
  flatten-to-`.usdc` intermediate; `ReadGeo` no longer re-parses through tinyusdz on the
  OpenUSD path.
- **Instancing:** PointInstancer is carried as a **native instancer provider** consumed
  by SceneGraph/ScanlineRender/Cycles (decided 2026-12-05), not baked to duplicate meshes.
- **Start point:** the parity harness already proves the pipeline —
  `Natron/tools/usd-scene-tests/scripts/flatten_usd.py` runs `pxr` out-of-process under
  Blender and already composes references/payloads, deinstances, bakes time samples,
  resolves inherited material bindings and rewrites texture paths. The production helper
  is that script hardened and packaged.

## 2. Why out-of-process (and not link / C-shim)

`pxr` on Windows is built with MSVC (`usd_ms.dll` + TBB etc.) and cannot link into the
MSYS2/MinGW Natron build. Options considered (from the strategy note):

| Option | ABI risk | Build cost | Verdict |
|---|---|---|---|
| Out-of-process pxr helper | none (separate process) | low | **chosen** |
| C-ABI shim DLL around MSVC `pxr` | medium (stable C surface + MSVC runtime shipping) | medium/high | defer; only if helper IPC/disk cost is unacceptable |
| Link `pxr` into Natron | high (needs MinGW build of USD, or MSVC pipeline move) | very high | reject for now |

On-machine evidence gathered for this scope (2026-12-05):

- Blender 5.2 ships **OpenUSD 0.26.3** (`pxr`, Python 3.13) and `usd_ms.dll` (47 MB).
- `usd-core` **26.11** has a **cp314 Windows** wheel (13.7 MB) — matches Natron's bundled
  Python 3.14, so no extra interpreter is required to ship the helper.
- The harness already runs every `pxr` operation as `blender -b --factory-startup
  --python <script>` (composition, flatten, deinstance, time bake), i.e. the exact
  architecture we would ship, just with Blender as the host.

The helper process boundary keeps the MinGW/MSVC C++ ABI question entirely out of Natron:
Natron only spawns a process, reads its files, and parses a manifest. It also isolates
crashes and USD version drift.

## 3. Gap inventory (measured this session, `pxr` probes)

| Scene / feature | Current tinyusdz behaviour | Root cause |
|---|---|---|
| `city` (`UsdGeom.PointInstancer`) | black render | no PointInstancer expansion; probe: 8 prototypes, **40,000 instances** at time code **184**, `mpu=0.01`, Z-up |
| `moorelane` (13.0 M verts) | parse fails | time-sampled enum (`visibility`); pxr resolves natively, and the instancer data only exists at the authored start time code |
| `classroom` authored | depth_rel 0.264 | **112 `UsdGeom.BasisCurves`** unsupported; also **52 `GeomSubset`**, **8 `SkelRoot`/`Skeleton`** |
| `humanfemale` (`UsdSkel`) | rest pose OK (harness flattens) | no skinning/morph evaluation; harness bakes rest pose out-of-process |
| all assemblies | needs external flatten | no references/payloads/variants composition |
| materials | displayColor + single texture traversal | deeper `UsdShade` (multi-texture remaps, primvars beyond displayColor) |

Note: `city`'s instancer has time samples only at `startTimeCode` (184), so the helper must
sample at the stage default/start time (not time 0) when baking.

## 4. Helper design and contract

### Invocation (Natron -> helper)

```
usdhelper --input <source.usd*> --out <temp.usdc> --time <default|frame> \
          --report <manifest.json> [--options <json>]
```

- Runs under `Natron-install/bin/usdhelper/python` (staged official CPython 3.14
  embeddable + `usd-core`); never `Blender`.
- Emits progress lines on stderr; `ReadGeo` forwards them to `progressStart/Update` and
  kills the child on cancel.
- Exit code + manifest (`source`, `helperVersion`, `usdVersion`, counts, warnings,
  baked features) drives the node's status message and cache key.

### Phase 1 output (recommended first)

- `pxr` opens and composes the full stage, samples at the requested time code,
  deinstances `instanceable` prims, and writes a **self-contained `.usdc`**.
- `ReadGeoArchiveUsd.cpp` keeps its existing tinyusdz read of that `.usdc` — the frozen
  reader is retained purely as the final flatten-parser, exactly as today's harness does.
- Closes: references/payloads/variants, `instanceable`, time-sampled enums, inherited
  material bindings, absolute/relative texture paths, `metersPerUnit`/`upAxis`
  normalization.
- Does **not** by itself close PointInstancer, curves, skinning or GeomSubset — those
  must be baked to meshes by the helper (Phase 2) or read natively (Phase 3).

### Phase 2 output (geometry bakers, still flattened `.usdc`)

- **PointInstancer** -> real meshes (apply prototypes x instance transforms; 40k city
  instances must be budgeted), or later a native instancer provider.
- **BasisCurves / Curves / NurbsCurves** -> tessellated `UsdGeom.Mesh` (approximate).
- **GeomSubset** -> per-subset material splits -> multiple mesh/material entries.
- **UsdSkel** -> bake rest pose (and optionally per-frame) into meshes.
- Cameras/lights are already imported; the helper keeps them in the flattened output.

### Phase 3 output (neutral archive)

- Emit the `GeoArchiveResult` contract directly (nodes / meshes / materials / anim
  samplers) as JSON or a small binary blob, so `ReadGeo` skips a second full tinyusdz
  parse (important for 13 M-vertex scenes) and can carry primvars/subsets/instancing
  without lossy USD round-trips.

### Natron-side wiring

- `GeoArchiveRuntime::loadFile` and `ReadGeo::loadGeoFromFile` route `.usd*` through the
  helper when available; fall back to the current direct tinyusdz read (legacy) with a
  clear status message when the helper is missing.
- Cache the flattened result keyed by `(source path, mtime, size, options, helper/usd
  version)` under a temp dir; delete on project close / LRU bound.
- Sequence handling: one helper run per resolved sequence frame (the existing
  `ensureSequenceFrameArch` LRU already provides the frame model).

## 5. Phases and acceptance

**Phase 0 - scope (this document).** Approve architecture and output mode.

**Phase 1 - composition helper + packaging.**
- Production helper (extend `flatten_usd.py`), bundled `usd-core`, `06-install` staging,
  `07-verify` round-trip, `ReadGeo` invocation + cache.
- Acceptance: `moorelane` loads (time-sampled enum + start-time sampling); `kitchen`,
  `kitchen_instanced`, `fullscene`, `humanfemale` parity unchanged or better; clean
  PATH headless `07-verify` DONE_OK.

**Phase 2 - geometry bakers.**
- PointInstancer, curves/NURBS tessellation, GeomSubset splits, UsdSkel rest/animation.
- Acceptance: `city` renders (compare to Blender, IoU/EV); `classroom` authored
  `depth_rel` drops from 0.264 toward 0 (curves present); no regression on Tier-1 calib.

**Phase 3 - neutral archive + fidelity.**
- Direct `GeoArchiveResult` output, deeper `UsdShade`/primvars, time-sampled animation.
- Acceptance: single parse per file (no double read); material parity on classroom /
  humanfemale; animation frame tests (`probe_usd_anim.py` equivalent).

**Phase 4 - hardening.**
- Cancellation, partial-failure UX, disk/temp limits, Linux/macOS pxr story, docs.

## 6. Packaging and build integration

- Vendor/pin `usd-core` (26.11, cp314) + `python-3.14.0-embed-amd64.zip` under
  `Natron/tools/usdhelper/vendor/` (gitignored); `06-install` unpacks them into
  `Natron-install/bin/usdhelper/`. Do **not** depend on Blender at runtime.
- Track the helper under `Natron/tools/usdhelper/`; install to
  `Natron-install/bin/usdhelper/` with `python/python.exe` + `usdhelper.py`.
- `ReadGeo` auto-discovers `<exe>/../bin/usdhelper`; `NATRON_USD_OPENUSD` /
  `NATRON_USD_HELPER_PY` / `NATRON_USD_HELPER_SCRIPT` remain as overrides.
- `06-install` stages the runtime + script; `07-verify` runs `usdhelper --version` and a
  minimal USD round-trip, and confirms `ReadGeo` still loads the existing USD fixtures.
- Keep tinyusdz and the `NATRON_HAVE_USD` gate as the fallback until the helper bundle
  ships everywhere.

## 7. Risks / mitigations

- **Size/perf**: `moorelane` (13 M verts) and `city` (40k instances) can make large temp
  `.usdc` files and slow expansion. Mitigate with scoped baking, budgeted expansion,
  native instancer later, and the Phase-3 single-parse archive.
- **Temp disk**: stream to a managed cache with LRU cleanup.
- **Version drift**: pin `usd-core`; helper reports its USD version in the manifest.
- **Lossy bakes**: curves/skinning become meshes (acceptable for import; document it).
- **Portability**: OpenUSD on macOS/ARM and Linux needs its own packaging decision
  (follow-up; the out-of-process boundary makes it a per-platform helper, not a Natron
  build change).
- **Licensing**: OpenUSD is Apache-2.0; compatible with Natron. Do not lift Blender's
  binaries; ship the `usd-core` wheel.

## 8. Decisions taken (2026-12-05)

1. **Output = neutral archive directly** (not a flattened `.usdc`). The helper writes
   `GeoArchiveResult`-shaped data; `ReadGeo` consumes it and skips the tinyusdz parse.
2. **PointInstancer = native instancer provider** in the engine (no mesh duplication).
3. **Build Phase 1 now.**

Remaining defaults unless changed: skinning rest pose first; curves tessellated
approximately; helper preferred for `.usd*` with tinyusdz fallback on failure.

## 9. Immediate next actions (after approval)

1. Approve the architecture + output mode (decisions in section 8).
2. Build the Phase-1 helper (harden `flatten_usd.py`), stage `usd-core` cp314, wire the
   `ReadGeo` invocation + cache.
3. Run the harness on `moorelane`, `kitchen_instanced`, `humanfemale` and a Tier-1 calib
   regression; record results in `tools/usd-scene-tests/PROGRESS.md`.
4. Then start the Phase-2 geometry bakers (PointInstancer + curves first, since those are
   the two visible classroom/city gaps).

## 10. Implementation status (2026-12-05)

Shipped this session (opt-in, tinyusdz fallback intact):

- **`tools/usdhelper/usdhelper.py`** — pxr helper: opens/composes the stage, samples a
  time code, deinstances `instanceable`, emits the hierarchy + meshes (per-corner `st`
  and `displayColor`, orientation flip) + `UsdPreviewSurface` materials + **native
  `PointInstancer` records** + cameras/lights metadata; tessellates
  `BasisCurves`/`NurbsCurves` to 4-sided tubes.
- **`tools/usdhelper/NEUTRAL-ARCHIVE.md`** — `.usdarc` format (magic + JSON manifest +
  buffers blob).
- **`Engine/Dev/Scene3D/ReadGeoArchiveUsdNeutral.cpp`** — process launcher
  (`CreateProcess`, clears inherited `PYTHONHOME/PYTHONPATH`, redirected log) + neutral
  archive parser into `GeoArchiveResult`.
- **`ReadGeoImport.h/.cpp`** — `GeoArchiveInstancerData`/`GeoArchiveInstancerPrototype`,
  node `isInstancer`/`instancerIndex`/`isInstancerPrototype`, per-frame
  `instancerTransforms`, and the opt-in dispatch in `GeoArchiveRuntime::loadFile`
  (`NATRON_USD_OPENUSD=1`; fallback to tinyusdz on any failure).

Verified end-to-end (helper enabled): `usd_read_test.py` 17/18 (only the animation leg
fails — v1 is static); `city` loads 8 prototype meshes + 1 instancer / 40,000 instances;
`classroom` 894 meshes (incl. 112 curves) / 609,142 verts single; `humanfemale` 89 parts /
73,664 verts (exact truth match).

**Not yet done (next):**
1. ~~Consumer-side native instancer rendering~~ **DONE 2026-12-06**: `ArchiveProvider`
   gained `isInstancerAt`/`getInstancerAt`/`getMeshDataByMeshIndex`/
   `getMeshMaterialProviderByMeshIndex` (implemented by ReadGeo over the visible idx
   space; prototype meshes keyed by archive mesh index). SceneGraph emits
   `eSceneNodeInstancer`; Cycles builds one shared `ccl::Mesh` per prototype mesh index
   plus one `ccl::Object` per instance transform; ScanlineRender shares the VBO and
   draws once per instance (`GeoData::instanceTransforms`); Viewport3D draws prototype
   meshes per instance. Also fixed `tools/usd-scene-tests/scripts/flatten_usd.py`
   erasing PointInstancer arrays (it copied the empty default instead of the time
   sample). Verified: `city` rig IoU 0.998–0.9998, EV ±0.03, PSNR ~72 dB vs Blender.
   **Prototype rows + overrides DONE 2026-12-07**: the helper emits each
   prototype's USD prim path/name, per-mesh prim paths/names and instance count;
   the neutral parser stores them on `GeoArchiveInstancerPrototype`;
   `ReadGeo::getEntryTree()` synthesizes prototype-root + prototype-mesh rows
   (real prim paths), and ArchiveTreeWidget marks the instancer rows (type
   "instancer", instance-count column) and lists prototypes as browse-only rows
   (their mesh rows are addressable by `GeoMaterialOverride`). `SceneGraph`
   resolves per-prototype overrides against prototype/mesh paths (exact,
   ancestor, or bare leaf) into `SceneNode::instancerPrototypeMaterial`, and
   Cycles builds a separate shared mesh per (prototype mesh, override) so one
   prototype can be re-shaded without touching the others. Verified with a
   2-prototype PointInstancer fixture (`usd_instancer_override.usda`):
   deterministic no-override renders are hash-identical, overriding
   `prototype_0/mesh_0` turns only its instances blue (avg R 0.52->0.30, B
   0.29->0.51) and `prototype_1` only its own (G 0.51->0.29); city reports
   `prototypes=8 instances=40000 first='/MediterraneanHills/Buildings/Prototypes/prototype_0'`.
   **Single-mesh mode** now flattens every instance into the merged mesh
   (`instancerWorld * instanceTransform` applied per copy; prototype material
   colors baked as face colors) instead of erroring "no triangle geometry
   found" when the file has only PointInstancer geometry. Verified: city single
   mode reports `0 parts, 80360000 verts, 24380000 faces | 1 instancer, 40000
   instances`, and the 4-instance fixture renders its two red + two green cubes
   at the authored positions.
2. ~~`listUsdSceneObjects` (Import Cameras/Lights) still uses tinyusdz~~ **DONE
   2026-12-06**: the helper now emits full `cameras[]`/`lights[]` records (rest world
   matrix with rootMatrix baked, authored-only lens/light values matching the tinyusdz
   leg) and `listUsdSceneObjectsViaHelper()` consumes them, reusing the geometry-load
   `.usdarc` when present; tinyusdz remains the fallback. `usd_camlight_test.py`
   DONE_OK on both paths.
3. ~~Animation samplers (xform/points time samples)~~ **DONE 2026-12-06**: the helper
   emits per-node composed-local-matrix samples (`anim.matrices`) and per-mesh point
   samples (`anim.points`) at authored time codes (absolute seconds); the neutral
   archive stores them on `GeoArchiveNodeData`/`GeoArchiveMeshData` and
   `evaluateUsdNeutralArchiveFrame()` interpolates them in-process (no pxr at render
   time). `usd_anim_cube` renders pixel-identical to the tinyusdz path and the smoke
   suite is 18/18 DONE_OK.
4. ~~`usd-core` staging + default helper~~ **DONE 2026-12-06**: `06-install` stages an
   official CPython 3.14 embeddable + `usd-core` 26.11 cp314 wheel at
   `Natron-install/bin/usdhelper/` (the MSYS2 Python cannot load the MSVC wheel:
   `python314.dll` vs `libpython3.14.dll`); `07-verify` runs `usdhelper --version` and a
   fixture round-trip. `usdOpenUsdHelperEnabled()` now defaults ON when a staged bundle
   or explicit env vars are present (`NATRON_USD_OPENUSD=0` forces the tinyusdz path);
   the dev `build-qt6` tree without a staged bundle still falls back to tinyusdz.

**2026-12-06 material fixes (helper parity):** once the helper became the default,
classroom rendered plain white. Three helper bugs were fixed in `usdhelper.py`:
(1) an unauthored/connected `emissiveColor` yielded `None`, and
`to_float3(None, [1,1,1])` enabled white emission on every material — only a real
value may enable emission now; (2) newer `pxr` returns a `UsdShade.ConnectableAPI`
from `GetConnectedSource()`, so `GetIdAttr()` threw and **all** texture maps were
dropped — the source is now normalized to a `UsdShade.Shader` (classroom textures
resolve again); (3) `inputs:normal` is filtered to real normal-map filenames (the
classroom asset wires AO/albedo images there). Also the helper cache key now includes
the helper script's size/mtime so a helper upgrade invalidates old `.usdarc` files.
Classroom authored now matches Blender's brightness (RGB avg 0.00166 vs 0.0019;
white before), humanfemale rig IoU 1.0, `usd_read_test` 18/18, camlight DONE_OK.

**2026-12-06 performance (MooreLane assembly):** `4004MooreLane_Assembly.usda` is10.4M verts / 10.6M faces / 707 meshes / 1144 nodes and is entirely left-handed.
Fixes: (1) helper NumPy path - pxr Vt arrays convert to NumPy with zero copy, the
left-handed winding flip is a vectorized per-face permutation, and buffer writing
uses `array` (helper 129 s -> ~5 s; NumPy shipped in `tools/usdhelper/vendor` and
staged by `06-install`); (2) the `.usdarc` is reused when the normalized source path + helper
content hash match (cold load ~6 s, reload ~0.6 s; GUI/Renderer share it; the
`%TEMP%` cache is bounded to ~4 GB); (3) multi-emit no longer bakes
mesh vertices per frame (that re-transformed 10.4M vertices on every frame
change); (4) SceneGraph caches local AABBs and the pivot pass no longer scans
every vertex per paint; (5) edge-index building is lazy/budgeted; (6) the 3D
viewport draws real geometry from a compact retained VBO above 2.5M triangles
(the AABB proxy stopgap was removed); (7) the helper wait and
neutral parse expose cancellable progress that pumps the GUI event loop. Parity
on classroom/kitchen/humanfemale/city is unchanged. The AABB proxy is a temporary
stopgap; see **`USD-PERFORMANCE-PLAN.md`** for the compiled-helper, GPU-VBO viewport,
retained SceneGraph and persistent-Cycles-sync plan (with Blender/Gaffer/Hydra
research).

**Remaining polish:** remove the legacy tinyusdz USD reader once the helper bundle
ships everywhere (it is now only a fallback). Temp `.usdarc` files (hundreds of MB for large scenes) currently persist in
`%TEMP%` until the OS cleans them.
