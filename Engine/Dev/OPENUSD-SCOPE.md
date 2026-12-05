# OpenUSD import scope (ReadGeo)

_Status: scope started 2026-12-05. Follow-up to the "OpenUSD decision (2026-12-05)" in
`RESEARCH_GAFFER_REUSE.md` (workspace root). This document scopes the work; it is not the
implementation. tinyusdz stays frozen as a legacy read-only bridge (see that decision)._

## 1. Decision summary

- **Backend:** OpenUSD (`pxr`) becomes the USD import engine for `ReadGeo`.
- **Delivery:** an **out-of-process pxr helper**. Natron never links `pxr`.
- **Helper runtime:** Natron's own bundled **Python 3.14** plus the **`usd-core` wheel**
  (confirmed: `usd_core-26.11-cp314-none-win_amd64.whl`, 13.7 MB, wheel-only).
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

- Runs under `Natron-install/bin/usdhelper/python` (staged from Natron's bundled 3.14 +
  `usd-core`); never `Blender`.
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

- Vendor/pin `usd-core` (26.11, cp314) in the local package set or a helper venv staged by
  `06-install`; do **not** depend on Blender at runtime.
- Track the helper under `Natron/tools/usdhelper/`; install to
  `Natron-install/bin/usdhelper/`.
- `06-install` stages the venv + script; `07-verify` runs `usdhelper --version` and a
  minimal USD round-trip, and confirms `ReadGeo` still loads the existing USD fixtures.
- Keep tinyusdz and the `NATRON_HAVE_USD` gate; add a separate helper-availability probe.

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
1. Consumer-side native instancer rendering: SceneGraph `eSceneNodeInstancer`,
   `ArchiveProvider::getInstancerAt`/`getMeshDataByMeshIndex`, Cycles shared-`ccl::Mesh`
   + per-instance `ccl::Object`, ScanlineRender `GeoData`/instance, Viewport3D draw, and
   ArchiveTreeWidget rows. Until then `city` parses but does not draw.
2. `listUsdSceneObjects` (Import Cameras/Lights) still uses tinyusdz; move it onto the
   helper (camera/light data is already emitted in the archive).
3. Animation samplers (xform/points time samples) so the neutral path matches tinyusdz's
   USD animation; then flip the helper to the default and retire the tinyusdz USD path.
4. `usd-core` staging in `06-install` + a `07-verify` helper round-trip check.
