# USD / 3D performance plan (2026-12-06)

Status: research + plan. Supersedes the temporary "AABB proxy" stopgap for large
scenes. Goal: Natron should open `4004MooreLane_Assembly.usda` in about the time
Blender does, navigate it at interactive rates **with real geometry**, change
frames without blocking, and keep Cycles re-sync cheap.

**Implemented first step (2026-12-06):** the AABB proxy is removed. The viewport
keeps its existing shader mesh cache for small/medium meshes and above 2.5M
triangles uses a compact retained VBO (vertex positions + normals + uint32
triangle indices) drawn with `glDrawElements`, with periodic pruning and a
`NATRON_VP3D_NO_FASTPATH=1` escape hatch. The "frame selected" (F) path now uses
the cached AABBs instead of rescanning 10M vertices. The USD archive cache is
keyed by a normalized absolute source path + helper content hash (GUI and
Renderer share it; install copies do not invalidate it) and is bounded to ~4 GB.
GUI-verified through the MCP bridge: MooreLane loads from cache in ~0.5 s and
the 3D viewport draws the real geometry (no proxy boxes).

**Milestone 2 DONE 2026-12-07:** compiled MSVC `usdhelper_native.exe` (static
scenes; exits 3 for instancers/curves/skinning/animation so `ReadGeo` falls back
to Python). MooreLane and Kitchen `.usdarc` output is byte-identical to the
Python helper.

**Milestone 3 (partial, 2026-12-07):** the neutral-archive mesh decode now runs
on a thread pool (up to 8 workers for large archives; independent `meshes[]`
entries are decoded in parallel, with the GUI progress callback pumped from the
loader thread and cancellation stopping new work). The existing helper wait and
parse progress already release the node mutex and pump the GUI, so the UI stays
responsive and Cancel works in both the helper and parse phases. Measured on
MooreLane (release build, no per-entry debug):

| Phase | Time |
|---|---|
| native helper (write 922 MB `.usdarc`) | ~2.0 s |
| neutral read (922 MB into RAM) | ~0.28 s |
| neutral JSON parse | ~0.02 s |
| neutral mesh decode (parallel) | ~0.13 s |
| runtime build | ~0.1 s |
| **cold open (helper + parse)** | **~2.6 s** |
| **reload (cached `.usdarc`)** | **~0.9 s** |

Note: `NATRON_DEBUG_GEOIO` previously dumped every node entry (`fprintf`),
which alone added ~35 s to a 1144-node load when stderr was redirected; that
dump is now gated behind `NATRON_DEBUG_GEOIO_ENTRIES`. The remaining gap to the
< 2 s cold target is the helper's 922 MB intermediate write (see the
direct-buffer/streaming note below); a true non-blocking node load (return
previous geometry, adopt on a worker) is deferred until the file-I/O path is
shortened.

## 1. Measured baseline (MooreLane 4004, this machine)

`4004MooreLane_Assembly.usda`: 10.4M verts, 10.6M faces, 707 meshes, 1144 nodes,
all `orientation = leftHanded`, 2543 composed prims, 21 cameras, 52 lights.

| Stage | Before | Now (2026-12-07) | Target |
|---|---|---|---|
| USD helper (geometry conversion) | 129 s (Python loops) | ~2.0 s native / ~3.4 s Python | **< 1.5 s compiled** |
| Natron cold open | minutes, frozen UI | ~2.6 s (cancellable) | **< 2 s** |
| Reload / reopen | 34 s | ~0.9 s (cached `.usdarc`) | **< 0.3 s** |
| Frame change | re-baked 10.4M verts | cheap (bake disabled) | cheap |
| 3D viewport | immediate mode, unusable | AABB proxy (no geometry) | **full geometry, interactive** |
| Cycles render sync | rebuilds all meshes | rebuilds all meshes | **incremental, like BlenderSync** |

The helper is the only Python in the geometry path; Natron's neutral-archive
parser is already C++ (~0.5 s for 922 MB). Python is a stopgap forced by the
MSVC/OpenUSD ABI, not a design choice.

## 2. How Blender handles this

Blender's USD importer is a **C++ `pxr` consumer** (`source/blender/io/usd/intern/
usd_reader_stage.cc`, `usd_capi_import.cc`), not Python:

- `UsdStage::Open` with an optional `UsdStagePopulationMask` (import a subset).
- `USDStageReader::collect_readers()` walks the stage with a prim-filter
  predicate, keeps PointInstancer prototypes in a separate pass, and supports
  scene instancing (`stage->GetPrototypes()`).
- Two loops: create all Blender objects, then read the data into them. The second
  loop is now being parallelised (Blender PR #133343). The PR's own numbers for
  **Moore Lane 4004**: data-loading loop **3680 ms -> 900 ms** with threading.
- Animated USD data is attached through a `CacheFile` modifier (lazy per-frame
  evaluation), not by copying the whole stage into Blender data.
- The viewport is a retained depsgraph drawn with GPU batches (`GPUBatch`/VBOs),
  not immediate mode; Cycles sync (`intern/cycles/blender/blender_sync.cpp`)
  keeps a persistent `geometry_map` keyed by geometry, re-syncs only IDs whose
  depsgraph `is_updated_geometry()` / `is_updated_transform()` flags changed,
  exports geometry multithreaded, and can keep the full render data
  (`Persistent Data`) across frames (BVH + VBO uploads once for unchanged
  objects).

Key ideas to copy: **C++ USD access, parallel data conversion, retained GPU
draw data, dirty-flag-driven incremental sync**.

## 3. How Gaffer handles this

Gaffer is built around **deferred, per-location evaluation**:

- `GafferScene` evaluates locations on demand ("Contexts"), one slice at a time,
  so a node never processes the whole scene at once. Multiple threads pull
  different contexts concurrently.
- Rendering expands the scene as a procedural: each location is handed to the
  renderer, which decides when to open children. The viewport uses the same
  procedural with an `IECoreGL` renderer that builds GL primitives (VBO-backed).
- USD is read through `IECoreUSD` (C++ OpenUSD). Gaffer 1.4 uses
  `ModelAPI extentsHints` for bounds, "significantly reducing the time to load
  bounds for large USD assemblies".
- The scene viewer is asynchronous: scene computation and GL drawing are
  separated, and the view updates progressively from background threads
  (Gaffer issue #2649).

Key ideas: **never materialize more than the consumer asked for; compute and
draw on background threads; use cheap bounds hints; keep a retained GL scene.**

## 4. How Hydra handles this

OpenUSD Hydra is a pull-based retained pipeline:

- The application inserts prims by type/path into a flat `HdRenderIndex`.
  A `HdSceneDelegate` answers data requests; a `HdRenderDelegate` creates backend
  primitives (Rprim/Sprim/Bprim).
- Scene edits do **not** rebuild the scene: the scene delegate sets fine-grained
  dirty bits in `HdChangeTracker` (`DirtyPoints`, `DirtyTopology`,
  `DirtyTransform`, `DirtyInstancer`, ...). During a render task, only dirty
  prims are synced, then the bits are cleared ("sync, not regenerate").
- Point instancing is native: an `HdInstancer` stores prototype indices and
  per-instance transforms; the prototype is drawn N times (nested instancers
  compose transforms).
- Sync can pull from scene delegates multithreaded; `CommitResources` is the
  barrier before task execution.

Key ideas: **flat retained index, dirty-bit sync, native instancing, parallel
data pull.**

## 5. Gap analysis for Natron

1. **Geometry conversion is Python.** The helper loops over vertices/corners in
   Python (fixed with NumPy, but still an interpreted orchestrator and a 922 MB
   intermediate archive). Blender does this in C++ directly into its data model.
2. **Whole-scene, synchronous import.** Natron parses/loads everything on the
   node load; Blender parallelises the data loop and Gaffer defers per location.
3. **SceneGraph rebuilt from scratch every paint.** `SceneGraph::rebuild` walks
   all nodes/meshes and recomputes transforms; Blender/Hydra retain the scene and
   update only dirty items. (The O(verts) pivot scan is fixed, but the walk is
   still per paint.)
4. **Viewport is immediate mode.** `Viewport3D::drawMeshNode` issues per-vertex
   GL calls and a per-face CPU shading loop. Blender draws retained GPU batches;
   Gaffer uses IECoreGL VBOs.
5. **CyclesRenderer rebuilds the scene per render.** BlenderSync keeps
   `geometry_map`/`object_map` and re-syncs only changed IDs. Natron creates a
   new `ccl::Mesh` per mesh per render, copying 10M verts.
6. **No dirty/version model between importers and consumers.** MeshData has a
   `version`, but the viewport and Cycles do not use it as a retained cache key
   (the viewport now caches AABBs only).
7. **The AABB proxy hides geometry.** Temporary; must be replaced by real GPU
   geometry.

## 6. Options for the USD data path

### Option A (recommended): compiled out-of-process helper (MSVC + OpenUSD C++)

Build a small `usdhelper.exe` with MSVC against the same `usd_ms.dll` that the
`usd-core` wheel ships, writing the existing `.usdarc` neutral archive with
direct memory writes.

- MSVC is available here: `C:\Program Files\Microsoft Visual Studio\2022\
  Community\VC\Tools\MSVC\14.44.35207\bin\Hostx64\x64\{cl,lib,dumpbin}.exe`
  (`clang-cl` is also in MSYS2).
- The wheel has `pxr/usd_ms.dll` + TBB DLLs but **no headers/import libs**.
  Need: matching OpenUSD headers (Apache-2, vendor the source headers) and an
  import library generated from the DLL exports (`dumpbin /exports` + `lib /def`
  + `/machine:x64`). Runtime DLL search path: the staged `pxr/` dir.
- The helper can use `UsdStage::Open`, `UsdGeom`, `UsdShade`, `UsdLux` exactly
  like the Python helper, but loops/memcpy in C++. Expected ~1-2 s for
  MooreLane and a smaller archive (no JSON/base64 overhead if we write binary
  buffers directly).
- Keep the Python helper as a fallback until the compiled one is verified.

### Option B: build OpenUSD with MSVC from source

Use `build_usd.py` (the script Cycles documents) to produce headers + libs
(statically link the helper, or ship the DLLs). More build time, but removes the
wheel-ABI/import-lib guesswork and gives a proper SDK. Good long-term if we also
want in-process pxr/Hydra later.

### Option C: in-process pxr / Hydra

Link OpenUSD into Natron. Requires either a MinGW build of OpenUSD (heavy,
historically rejected) or moving Natron's Windows build to MSVC. Alternatively,
load a C-ABI shim DLL around `usd_ms.dll` and use Hydra's scene delegate/
render delegate directly. Highest payoff (retained Hydra scene) but the largest
change; keep as Phase 4.

## 7. Rendering plan (viewport)

Replace the proxy with retained GPU geometry:

1. **Per-mesh GPU cache** keyed by `(MeshData*, version)`:
   - VBO: interleaved position/normal (and optionally uv/color for small
     meshes).
   - IBO: uint32 fan-triangulated indices.
   - Build once on first draw; invalidate on `version` change; LRU/prune stale
     entries on file reload.
   - Draw with `glDrawElements` (client arrays / VBO); no per-vertex calls.
2. **Frustum culling** using the cached local AABB transformed by
   `SceneNode::worldMatrix` (plane extraction from the current proj*view).
3. **Native instancing draw**: one prototype VBO + `glDrawElementsInstanced` or
   per-instance matrix uniforms for PointInstancers (already native in Cycles/
   Scanline).
4. **Wire overlay**: separate edge IBO built lazily only when the wire shading
   mode is selected and under a face budget.
5. **Remove the automatic AABB proxy.** Keep the proxy only as a last-resort
   fallback if VBO allocation fails, behind an explicit env/debug switch.
6. **Optional LOD**: skip sub-pixel meshes; not needed if VBO + culling work.

## 8. Rendering plan (Cycles)

Mirror BlenderSync:

1. Persistent `ccl::Scene` and maps keyed by `MeshData*` + version, material,
   transform.
2. Per frame, compute changed objects (SceneGraph dirty flags / version
   comparisons), re-sync only those meshes/objects; leave BVH and unchanged
   geometry intact.
3. Multithreaded mesh conversion (a task pool over changed meshes).
4. Reuse `ccl::Mesh` for identical `MeshData` (instances) and update only
   `ccl::Object` transforms.
5. Keep the existing native instancer path and the "persistent data" equivalent
   between frames.

## 9. Loading plan

1. Compiled helper (Option A) to remove Python from the data path.
2. Parallel neutral-archive parsing: parse meshes/materials on a thread pool
   (bounds and buffer copies are independent), merge into `GeoArchiveResult`.
3. Async node load: run helper + parse on a worker; keep the node in a
   "loading" state, return empty/previous geometry to consumers, and adopt the
   result under the node mutex when done. Keep the existing cancellable progress.
4. Optional direct-to-GPU path: if the compiled helper writes the neutral archive,
   the viewport can upload VBOs while parsing (streaming) instead of after the
   whole archive is materialized.

## 10. Milestones and acceptance

| # | Work | Acceptance |
|---|---|---|
| 1 | VBO viewport cache + frustum culling; remove proxy | MooreLane navigates at interactive rate with full geometry; no AABB-only view |
| 2 | Compiled MSVC USD helper (Option A) | MooreLane helper < 1.5 s; cold open < 2 s; `.usdarc` smaller; Python fallback intact |
| 3 | Async/parallel load | UI stays responsive; cancel works; cold open < 2 s |
| 4 | Cycles persistent sync | Frame change re-sync < 1 s; unchanged meshes not re-copied; renders identical to current |
| 5 | Retained SceneGraph / dirty updates | No full node walk per paint; only changed entries rebuilt |
| 6 | (Optional) Hydra/C-ABI in-process | Retained Hydra scene delegate; evaluate ROI |

## 11. Research questions / spikes

- Can MSVC link the wheel's `usd_ms.dll` using vendored OpenUSD 26.11 headers and
  a generated import lib? (Spike: build `usdhelper.exe --version` and a cube
  round-trip.)
- Does the wheel's USD version exactly match the headers (ABI/struct layout)?
  If not, use Option B (build OpenUSD 26.11 with MSVC).
- GPU memory budget for MooreLane (10.4M verts: ~250 MB VBO + ~170 MB IBO;
  acceptable on target GPUs?).
- Frustum culling: plane extraction vs reusing the viewport camera matrices.
- Cycles: how much of `CyclesRenderer::render` can be retained without breaking
  motion blur / AOVs / light groups?
- Do we need a background scene-graph builder (Gaffer-style contexts) or is a
  parallel one-shot build enough for these assets?
- Long-term: is an in-process Hydra scene/render delegate worth it versus a
  retained Natron SceneGraph?

## 12. References

- Blender USD importer: `source/blender/io/usd/intern/usd_reader_stage.cc`,
  `usd_capi_import.cc`; parallel data loop PR #133343 (Moore Lane 4004 data loop
  3680 ms -> 900 ms).
- Blender Cycles sync: `intern/cycles/blender/blender_sync.cpp` (`geometry_map`,
  `sync_recalc`, `Persistent Data`).
- Gaffer: "Performance Best Practices" (deferred evaluation, complexity metric,
  instancing), "Contexts" (per-location slices), asynchronous scene viewer issue
  #2649, Gaffer 1.4 `IECoreUSD` ModelAPI `extentsHints`.
- OpenUSD Hydra: `HdRenderIndex`, `HdSceneDelegate`, `HdRenderDelegate`,
  `HdChangeTracker` dirty bits, `HdInstancer`; SIGGRAPH 2019 Hydra slides
  ("pull system", sync/prepare/commit/execute).
