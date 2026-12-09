# Natron 3D System
- **USD scrub speed: no per-frame file reload (2026-12-09)** - the ReadGeo File knob is `setAsInputImage`, so `KnobFile::evaluateValueChangeOnTimeChange()` pushes an UNCHANGED value with the `TimeChanged` reason on every non-playback timeline tick (scrub / +/-1 / random jump - NOT playback), and `ReadGeo::knobChanged` re-ran `loadGeoFromFile` for it: it re-parsed the (now ~146 MB) native USD archive and cleared the per-frame caches on every step. The file branch now ignores the `TimeChanged` reason; a real path edit / Object change / Re-import still reloads. Measured on `anim.ntp` (HumanFemale.walk): a scrub step drops ~2.3 s -> ~0.12-0.18 s in both single- and multi-mesh modes (the 3D rebuild itself is ~22-30 ms: eval ~7 ms + merge ~14 ms). The viewport TRANSIENT-EMPTY guard also snapshots only when the time changes and retries at 40 ms (was 8 ms x 12), resetting its budget per step. Timing hooks: `NATRON_GEOIO_TIMING=<file>` logs `[BST] eval/merge` and `[VP3D] rebuild`.
- **Camera3D lens shift + sensor fit, USD camera offsets (2026-12-05)** - added normalized **Lens Shift X/Y** knobs (fractions of the H/V aperture, matching Blender `shift_x/shift_y`) and a **Sensor Fit** choice (Independent/Horizontal/Vertical). `CameraProvider` exposes the shift and `CameraMath::composeProjectionMatrix` applies the off-centre frustum terms; Cycles viewplane, ScanlineRender (main + motion-blur samples + previous-frame velocity), Viewport3D, Project3D and UVProject all honour it. USD `horizontalApertureOffset`/`verticalApertureOffset` import as `offset/aperture`, and cameras get `sensorFit=Horizontal` (Blender's importer) while keeping their authored apertures (the fit only derives on an explicit user choice, so knob-value parity and the `usd_camlight_test` vAperture check pass). Verified with `calib_shift` (plane) and `calib_shift_cube`: a camera with 6/3 mm aperture offsets places the cube marker at the same screen position in Blender and Natron. Classroom authored and humanfemale renders unchanged; `07-verify` DONE_OK.
- **USD primvar base color (`displayColor`) + factor×texture material bridge (2026-12-05)** - HumanFemale's hair/iris/pupil materials drive UsdPreviewSurface diffuseColor from a `UsdPrimvarReader_float3` (`varname="displayColor"`), so Natron rendered the hair white and was +0.9…+1.4 EV brighter than Blender. `ReadGeoArchiveUsd` now reads `primvars:displayColor` into `MeshData.vertexColors` (all interpolations, per corner), sets `GeoImportMaterial::baseColorFromVertexColor`, and `CyclesRenderer` binds the mesh's named `geo_face_color` attribute to Principled Base Color (equivalent to Blender's color-attribute node). `MeshData::vertexColorsAreMaterial` distinguishes these primvar colors from merged-mode baked part colors, so node-level materials are not tinted by displayColor. Also added base-color **factor × texture** (VectorMath multiply) for file materials whose scalar is non-white (glTF baseColorFactor, FBX map value, USD diffuseColor tint) instead of discarding it, and roughness/metallic now honour the explicit UsdUVTexture **output channel** (`outputs:r/g/b`) instead of hardcoding glTF's G/B packing. Verified by the Blender parity harness: humanfemale rig **EV +0.88/+1.41/+1.44 → +0.02/+0.10/+0.11**, PSNR **69–71 → 93–96 dB**, hair now correctly reddish; kitchen/fullscene remain pixel-accurate (EV ≈0, PSNR 72–104), classroom authored unchanged (EV +0.02; its remaining difference is catmullClark subdivision, not materials). `usd_read_test`/`usd_camlight_test`/`usd_rebuildmaterials_test` DONE_OK.
- **Cycles USD light bridge: linear E∝I, UsdLux radiance, point size + sun angle (2026-12-05)** - the three outstanding render-only USD issues. (1) `CyclesRenderer` set BOTH `ccl::Light::strength` and the emission-shader strength to `intensity*10`, so irradiance was quadratic in intensity and the colour was squared. It now emits a white unit-strength shader and puts `colour * intensity * 2^exposure * (PI point/spot/area, 4 distant)` on `Light::strength` (Blender's Cycles-exporter / UsdLux-Hydra mapping), making E proportional to I. (2) Lights now `set_normalize(false)` (UsdLux radiance semantics) so emitter radius/area scale power like Blender, and Point/Spot `set_is_sphere(false)` (Blender's `use_soft_falloff` maps to the ad-hoc oriented-disk model) - this fixed the authored-classroom +3.2 EV over-brightening from point lights inside lamp fixtures. (3) Distant lights finally set `Light::angle`, and the importer stores `2 * inputs:angle` (Blender's USD importer treats the authored value as a radius; the sun's rendered energy scales as angle²); `Light3D` `spotAngle` min dropped to 0.01° so 0.526° suns are not clamped. All USD light pre-compensation (sqrt for area/point/distant, the `(r/0.5)²` point fudge) and the `blenderConventionUsd` ReadGeo knob/`UsdConvention` were deleted; raw USD intensity/exposure now map directly. Verified with the Blender parity harness at 320 px/8 spp: every `calib*` light (distant 0.526°/1°/10°/1000 units, SphereLight r=0.08/0.18/0.5 + near-field, RectLight 3 sizes) within 0.03 stops, classroom authored EV +5.43 -> **+0.02**; `usd_read_test` 18/18, `usd_camlight_test`, `usd_rebuildmaterials_test` DONE_OK. NOTE: native Light3D lighting now uses the standard radiance scale (not the old arbitrary x10 quadratic bridge), so legacy hand-lit Cycles scenes may need re-balancing.
- **TraceMask GUI: proxy 2D tracing + reactivity (2026-11-30)** - the 2D viewer renders zoomed-out views at a mipmap level (8% zoom ~ level 3-4), and `render()` refused to trace unless the input image was full-res, so the first load showed black in 2D while 3D (which preps at scale 1) worked. The render path now traces from **any** mipmap level: `buildCanonicalDoc` maps buffer pixels to canonical space with the exact inverse of `getBounds() = getRoD().mipmapLevel(level)` (pixel aspect + `2^level`, including the pixel-window origin), so a proxy trace lands at the right place/size. The snapshot stores its source `mipmapLevel`; a full-res snapshot is reused for coarser renders, a finer render re-traces, and 3D/vector getters (`getMeshData`, `getShapeDocument`) only accept full-res snapshots (a proxy snapshot triggers the existing scale-1 prep). An empty snapshot with a matching key is now considered up to date (it no longer re-traces every paint or blocks later param edits), so threshold/invert/channel/precision and shading/WriteOn edits react again. A degenerate or missing input image schedules a throttled 500 ms viewer repaint so the trace retries after the reader decodes (first-load black). The process-wide render gate is now a **try-lock** in `render()`: when a prep owns it the 2D render rasterizes the current snapshot instead of blocking while holding the framework's upstream locks (removes the remaining render-vs-prep ABBA). `MASK_CHECK DONE_OK`; GUI launch verified.
- **TraceMask chain architecture rewrite (2026-11-30)** - the dual 2D/3D output now hangs off a single immutable per-frame `TraceSnapshot` (doc + mesh + time + input hash + Map Channel/Threshold/Invert/Curve Precision). Only `render()` and the on-demand 3D prep produce a snapshot; `getMeshData`/`getShapeDocument` are read-only projections and never mutate or borrow another node's state. `getMeshData` returns geometry only from the tail of an immediate TraceMask chain (following Dots): intermediate links expose no 3D mesh, while 2D pipes through the normal render stack with no chain limit. Chained prep runs on one single-flight dedicated worker under a process-wide recursive render gate (the node is already `eRenderSafetyUnsafe`), so a prep's nested chain render cannot overlap a 2D render of the same chain - this fixes a real deadlock on a 10-link brush/pen sweep. The worker clears `traceRunning` on its own thread (headless `-t` has no event loop, so the old `QFutureWatcher::finished` path could wedge every wait forever) and the abort-aware wait has no fixed timeout/chain cap. Timer-driven auto traces (250 ms hash poll, 0 ms input check, timeline scrub) were removed: the 2D render path and the 3D getters keep the snapshot current on demand, which also eliminates the cross-frame trace storm. `getMeshData` validates the full snapshot key, so same-frame upstream/knob edits re-trace instead of returning a stale mesh. The stress harness now proves 3/6/10-link chains plus a 6-link chain with an interleaved Blur, tail-only 3D (intermediate links absent from the SC dump), same-frame edits, tail-knob 2D/3D, doc survival across a 3D render, brush/pen sweep and churn. `MASK_CHECK DONE_OK`.
- **Mask/VR review follow-ups (2026-11-28)** - (1) **ReadMask reload duplication**: the imported tree's identity (layer/curve script names + the bake occurrence map) is now persisted in a hidden `importedItemIdentity` string knob; `removeImportedItems` lazily adopts it after a project load, so Re-import / Auto Rebuild replace the tree instead of appending a second one (save→load→re-import and fit-mode rebuild keep one tree; probe `readmask_reload_check.py`). (2) **SvgParser compound paths + budgets**: `fill-rule` (presentation attribute and inline style) is parsed; a multi-subpath `<path>` is flattened, nested by point-in-polygon, and holes are emitted as `eMergeMinus` in depth order (evenodd parity / nonzero winding). `<use>` expansion is bounded in depth (8, cycle-safe), total replayed subtrees (64) and total emitted shapes (10 000, a safety net; the main document is not capped by the replay budget). (3) **Roto Minus was A-B, not a hole**: the internal Merge operation for a Minus item is now Out (A*(1-B)) with the inputs swapped (A = upstream, B = shape), the first item is forced to Copy (base), and Minus/From/Difference are excluded from the global-merge concatenation. ReadMask now carries the parsed subtractive flag into the Roto item and calls `refreshRotoPaintTree()` after import, so compound-path holes cut in the 2D mask (donut probes pass) instead of emptying the frame. (4) **MaskToGeo >128 contours**: flat fill batches by *family* (outer + its holes) when subtractive contours are present; family building is order-independent (all outers first, then holes) because the Roto render order can present a hole before its outer. Standalone minus shapes keep the old document-order fallback. The 130-contour hole-point assertion passes (the earlier 128-shape cap truncated the file and dropped the hole; fixed). (5) **TraceMask Info/stale mesh**: an inline (render-path) trace queues a coalesced main-thread `refreshAfterTrace(true)` (direct call when already on the main thread); `ensureTraced` now waits (bounded, 3 s) for an in-flight async trace to publish instead of returning a stale mesh, which also covers chained TraceMasks (new chain probe). (6) **ChromaticAberration VR seam**: the radial split follows the sphere's great circle (`t = (C×P)×P`, local east/north components), so it is continuous across the 0/360 seam and fades to zero at the antipode; Rotation rotates the split direction (not the sampling grid), so it cannot tear either. Probes: `MASK_CHECK DONE_OK`, `VR_CHECK DONE_OK` (identity passthrough + seam continuity with/without Rotation). (7) **ReadMask playback**: `onTimeChanged` no longer skips `eTimelineChangeReasonPlaybackSeek`; with Auto Rebuild on (default) a sequence animates without Bake Sequence (resolved-path check + persisted identity keep it duplicate-free). (8) **Roto >64 shapes**: the stock Merge plugin caps A inputs at 64, so the global-merge concatenation blacked out the tail (alpha 0 after shape #65 while the 3D mesh was fine); concatenation is now disabled above 64 items (per-item merges). (9) **ReadMask import guard/stall**: new `Max Shapes` knob (default 256) refuses an oversized import with an error-log warning and keeps the previous tree; the import loop suppresses the per-item tree refresh + Python field declaration and runs one refresh at the end. (10) **TraceMask upstream changes**: change detection now also compares the direct input's `getHashValue()` (recorded after every trace), so an edit two or more nodes upstream (Read -> Grade -> Blur -> TraceMask) re-traces; the render path checks the hash before reusing the published doc. (11) **TraceMask chains**: the one-shot `ensureTraced` worker wait is bounded (5 s) and a 3-link chain probe (A->B->C) is in the harness. (12) **MaskToGeo overhang/UVs**: a subtractive contour attaches only when its bbox and a majority of probes are inside the outer (an overhanging hole falls back to standalone-minus); the bottom cap mirrors U so textures are not reversed underneath. (13) **ReadMask playback**: a per-frame in-place bake-core update was tried and **reverted** (it crashed on playback: endChanges/evaluateChange per frame is re-entrant on the timeline slot); sequence frames rebuild through `importFile` (valve + suppression remain). (14) **TraceMask follow-up fixes**: the input hash is now recorded on every publish path (inline render, async worker, one-shot ensure), so the hash change detection does not re-trace on every render; `ensureTraced` always spawns a dedicated fetch thread (running inline on a worker corrupted TLS three links deep and crashed), the one-shot worker is tracked and joined in the destructor (deleting nodes no longer leaves a worker writing into freed state / the next node blank), and a 250 ms input-hash poll re-traces on upstream changes that do not emit the direct input's `knobsAgeChanged`. A stacked TraceMask consumes the inner node's published doc/mesh directly (building the outer mesh from it) instead of re-rendering the inner through `fetchInputPlane` on the same worker, which re-entered the framework TLS and crashed two links deep. `refreshAfterTrace` no longer calls `renderCurrentFrame` on connected viewers: in a chain that was re-entrant (A's refresh rendered B, B's rendered A) and hung/breaks the app; it now only bumps the knob age (2D viewers repaint from it) and requests a 3D repaint. `ensureTraced` also reuses an in-flight one-shot `ensureWorker` instead of overwriting it on concurrent consumer calls, and `render()` traces inline whenever the scale-1 input image is already at hand for a new frame or changed input (even while an async trace is running) while keeping `inlineTraced` set after a 0-shape trace so empty traces do not re-trace on every render. (15) **TraceMask 3-chain crash/hang (follow-up report)**: `render()` no longer calls `refreshAfterTrace`/`incrementKnobsAge`; it updates the Info label in place and only when on the main thread, so a render can no longer bump the knob age and cascade a re-trace storm A->B->C. `ensureTraced` never blocks the main thread (it kicks the inline trace and returns; background consumers wait on the published doc), and the one-shot `ensureWorker` is checked/created/cleared under `stateMutex`. New probe `tools/mask-tests/tracemask_chain_stress_check.py` (ReadMask -> CImgBlur -> Grade -> TraceMask x3 into a 2D Write and a Cycles Scene3D): sweeps 8 frames with animated blur/grade, asserts the traced mesh width tracks the input (1.478 -> 1.381 world units), asserts a same-frame knob change re-traces, toggles Brush/Pen on all three nodes, and runs a 30-render churn with a live event loop (queued main-thread slots pumped). `MASK_CHECK DONE_OK`. (16) **TraceMask chain: the outer node ignored its own knobs**: `ensureTraced` copied the inner TraceMask's published doc into the outer node (`_imp->doc = innerDoc; docTime = time`), so any 3D consumer (3D viewport `getMeshData`, Cycles, MaskToGeo) silently replaced the outer node's trace with the inner one - the 2nd of 2 TraceMasks stopped reacting to mapChannel/threshold/invert, and its 2D output reverted to the inner shapes after a 3D render (probe: 2D hash d8176e6e -> 832461eb across one Cycles render). The stacked branch now prefers this node's own doc for the requested time (mesh built from it, doc untouched) and only borrows the inner shapes when it has none, publishing them with `docTime = -1` so the next 2D render still re-traces with this node's knobs; a re-check after the inner is brought up to date closes the race with `render()`. Regression checks in `tracemask_chain_stress_check.py` (downstream invert changes the 2D output; the doc survives a 3D render). `MASK_CHECK DONE_OK`.
- **Roto panel wedge fixed at the source: lock changes with nothing selected no longer disable all knobs (2026-11-26)** - the follow-up to the Feather/Opacity wedge: `RotoContext::onItemLockedChanged` recomputed EVERY settings-panel knob's enabled state from the selection and, with NOTHING selected (the state right after an import, or after any lock change with an empty selection), disabled all of them - General / Shape / Transform / everything. The panel knobs now follow the selection only: an empty selection leaves them at their current (stock default = enabled) state; the dirty/enabled recompute still runs whenever unlocked beziers ARE selected. Together with `setImportedShapesLocked` skipping no-op lock changes, no import path can wedge the panel; the knob enabled state does not serialize, so a restart also clears any wedged project. Harness green (MASK_CHECK DONE_OK), 07-verify DONE_OK.
- **ReadMask Feather/Opacity panel controls wedged by the shape lock (2026-11-26)** - after the lock feature landed, every `setLocked` call - even an UNLOCK - emits `onItemLockedChanged`, which recomputes the Roto settings-panel knobs' enabled state from the CURRENT selection (`enabled = unlocked selected beziers > 0`); firing it at import time with nothing selected disabled the Feather/Opacity/Color panel controls until the user selected a shape. `setImportedShapesLocked` now skips items already in the target state, so the static-file path (fresh curves, default unlocked) fires nothing and the panel stays live; the sequence lock still fires once (editing is blocked anyway) and the bake unlock restores the panel as soon as a baked shape is selected. Harness green (MASK_CHECK DONE_OK), 07-verify DONE_OK.
- **TraceMask Invert partial blocks + trace/extrude slowdown (2026-11-26)** - (1) with Invert on, foreground = BELOW threshold, so a still-decoding input (black/transparent or half-decoded tiles) traces as one huge blob or tiled solid blocks that PUBLISH (non-empty doc at the current time) and stick: the all-zero guard missed it because garbage planes are not all-zero, and nothing retraces after the decode completes (a reader decode does not bump knobsAge). traceFromImage now flags the degenerate plane two ways: all values zero, or Invert with foreground coverage > 90% (a legit dark-subject-on-bright trace stays far below) - both publish nothing and re-arm the inline retry. The retry itself is throttled to one attempt per 0.5 s (the unthrottled per-zoom re-trace of the full plane WAS the reported slowdown; getMeshData traces synchronously). (2) Trace speed + extrude: the doc flatten used the default 16 samples per segment, but traced shapes carry zero tangents (straight segments), so 1 sample per segment is EXACT and cuts the polyline point count 16x - directly speeding the 2D raster, the ribbon band, and the libtess tessellation/extrusion walk. Harness green (MASK_CHECK DONE_OK), 07-verify DONE_OK.
- **TraceMask black zoom levels: empty-trace stickiness fixed (2026-11-26)** - the resurfacing "some zoom levels black fully or partially" was the early-trace race again, from the other side: a trace of an input whose decode was still in flight sees an ALL-ZERO plane, `doTraceBinary` finds nothing, and an EMPTY document is published at the current time - every later check (`ensureTracedInternal`'s `hasDoc && docTime == time`, the per-zoom renders) then treats it as up-to-date and the node stays blank until an unrelated event. Two fixes: (1) `traceFromImage` distinguishes a DEGENERATE plane (all values zero = input not ready) from a legitimately empty trace - the degenerate case publishes nothing and just resets the inline-trace guard so the next render retries, while a real "nothing above threshold" still publishes the empty doc; (2) `ensureTracedInternal` treats an empty published doc as stale and retraces once when the input's knobs age differs from the age the empty trace saw (no loop: an empty trace records the age). Harness green (MASK_CHECK DONE_OK), 07-verify DONE_OK.
- **ReadMask file dialog filters to SVG (2026-11-26)** - the File knob gains a vector-file flag (`KnobFile::setAsVectorFile`); `KnobGuiFile::open_file` passes `svg` (BARE extension - the dialog's `setDefaultFilter` builds `*.%1` and a `*.svg` filter produced the broken `*..svg`) as the only filter for vector knobs instead of the whole reader-format list, so the sequence-capable dialog offers SVG files only for the moment (more vector parsers can extend this later). Built, staged, MASK_CHECK DONE_OK, 07-verify DONE_OK.
- **ReadMask Feather Splines removed, TraceMask WriteOn always-on, 3D viewport mesh material colors (2026-11-26, sixth round)** - (1) ReadMask's Feather Splines checkbox is gone: the import always zeroes the feather distance/fall-off (the vectorNuke clean single-line vectors); the "on" path left node defaults nobody used. (2) TraceMask's WriteOn group drops its Enabled checkbox: Start/End always define the reveal window (defaults 0/1 = the full contour; the group still folds). (3) The 3D viewport drew every plain MeshProvider mesh in the default grey, ignoring the node's material - a TraceMask shape looked white/grey whatever Brush Color was chosen (Cycles was correct: the material resolves the brush color). The GL mesh fill now queries MaterialProvider::getMaterialBaseColor on the mesh source (unless a material is connected, which still wins), so the viewport matches Cycles. Verified: harness green (MASK_CHECK DONE_OK incl. the tmcolor check - CYCMAT base green + 2D green fill), 07-verify DONE_OK.
- **ReadMask Import Colors checkbox removed (2026-11-26)** - the toggle did nothing user-visible (the SVG fill/stroke colors are the shapes' identity: the import always applies them to each curve's color/opacity), so the checkbox is gone and the import is unconditional. The knob was default-on and the "off" path only produced uniformly-colored shapes no one wanted. Also removed the temporary RMCOLOR/RMRENDER debug prints from the color investigation. NOTE: the user-reported "color fills disappear from SVG import" is a PRE-EXISTING render-path bug (verified by stash test against the baseline: the internal RotoOFX/merge chain outputs alpha=1 with rgb=0 inside shapes, though the per-curve color knobs hold the correct values) - open for next session.
- **Locked roto shapes keep their overlay color (2026-11-26)** - ReadMask's file-driven shape lock exposed stock RotoPaint behavior: locked shapes drew flat grey (0.8 grey) in the viewer overlay instead of their item color, which read as "the SVG color fills disappeared" on imported vectors. The overlay now always draws the item's own color (both the stroke and Bezier paths); the lock still blocks control-point editing (`selected && !isLockedRecursive`). Static-file imports are unlocked since the previous round anyway, so colors are back either way. Harness green (MASK_CHECK DONE_OK), 07-verify DONE_OK.
- **TraceMask tab renamed TraceMask, WriteOn group restored, dev remnants cleaned (2026-11-26, fifth round)** - the first tab is now "TraceMask" (was "Mask Trace", before that "Shape Trace") and stale Krokodove-parity wording is gone from the node description and header docs. WriteOn is back as a foldable group on the TraceMask tab (open by default): Enabled / Start / End clip the pen outline to an arc window along each traced contour, for draw-on reveals - the 2D outline strokes the extracted open sub-polyline (rounded reveal ends) and the 3D ribbon switches from the closed band to the same open quad-walk, with dash/dot patterns applied inside the window; the brush fill is unaffected. All three knobs ride onMeshKnobChanged (rebuild + viewport refresh). A units bug caught by the harness en route: appendStrokeContours was interpreting the window fractions as absolute arc lengths (the ribbon collapsed to the first segment); the window is now scaled by the contour arc length. Harness green (MASK_CHECK DONE_OK), 07-verify DONE_OK.
- **ReadMask static-file editability, TraceMask pen defaults + dotted + zoom-blank retry, Mask Trace tab (2026-11-26, fourth round)** - (1) the shape lock was applied to ALL imports: a static (non-sequence) SVG now stays EDITABLE - only a sequence import locks until Bake Sequence (nothing re-imports under the user on a static file). (2) TraceMask defaults: Pen Join Type Bevel (miter spikes on traced corners), Pen Thickness 5px. (3) Dotted vs Dashed rendered identical strokes (both were the Dash 1/Space 1 pair, dotted just adding round caps): Dotted now emits true dots - the on-run is the dot diameter (the pen width) and the gap follows Dash 1 x Line Scale. (4) Zoom-blank viewer levels: an early trace of an input that was not ready published an EMPTY document that stuck (every zoom level re-rendered the empty doc - black) until an unrelated event; render() now treats an empty published doc as bootstrap and retries the inline trace (the guard resets on the empty publish), so the shapes load on the next paint. (5) "Shape Trace" tab renamed "Mask Trace". Harness green (MASK_CHECK DONE_OK), 07-verify DONE_OK.
- **TraceMask viewport sync + zoom-invariant pen, ReadMask bake gating + shape lock (2026-11-26, third round)** - five follow-ups from GUI use. (1) TraceMask 3D geometry lagged shading edits until an unrelated event: the mesh rebuild runs off-thread, and the repaint the knob edit scheduled (KnobGui::onInternalValueChanged -> redraw3DViewports) happened before the worker published the new mesh - the on-demand viewport then showed the stale geometry with no further paint scheduled. refreshAfterTrace now also calls redrawAllViewers() when the rebuild/trace lands. (2) Pen thickness changed with zoom: it was consumed as OUTPUT pixels, so the 2D viewer's downscaled renders (zoomed out) drew the outline proportionally thicker; thickness (and the dash pattern) are canonical-space and now scale into each plane's pixel space like the polylines. (3) The perceived "thickness clipped by the shape" is the centered stroke's semantics: with Brush + Pen on, the fill covers the ribbon's inner half, so the silhouette grows by half the thickness (matches the 2D pen-over-brush exactly). (4) ReadMask's Bake Sequence button is now disabled unless the file knob is a sequence pattern ('#' or printf token) - a static file has nothing to bake (state refreshed on file edit, Re-import, and creation). (5) Imported shapes are LOCKED while file-driven (the next import regenerates them by design): the Roto tree shows the lock icon and CP editing is refused; Bake Sequence unlocks the baked (now project-native) curves. Harness green (MASK_CHECK DONE_OK), 07-verify DONE_OK.
- **TraceMask: shading drives the 3D mesh; ReadMask timeline slot signature (2026-11-26, second round on the same report)** - the user's "pen/brush/thickness do nothing in 3D" was by design (the mesh was always the filled traced shapes, the Shading knobs fed only the 2D raster); per the follow-up the Shading page now drives geometry: `buildMeshFromDoc` emits the brush fill (when Brush Enabled) PLUS the pen outline stroked into a closed band contour (outer ring forward + inner ring backward, miter/bevel/round joins from Pen Join Type, per-vertex width from Pen Thickness x Pen Thickness Bias taper) unioned with the fill through the same libtess path; a dash/dotted Pen Line pattern strokes one quad + caps per "on" run (round caps/dots as 16-gon discs). All shading knobs connect to `onMeshKnobChanged` (rebuild off the main thread, coalesced like the geometry knobs) and `penLineType` rebuilds too; Brush/Pen Enabled off/on drop/add the fill/ribbon, and Extrude Depth extrudes whatever shading shows. Traced shapes now flatten as straight polygons (zero tangent offsets): the Catmull-Rom tangents the tracer used to set bulged up to ~15% of the edge length past every sharp corner in BOTH the 2D raster and the mesh (the 3D fill measured 518px wide vs the 400px source rect; corner overshoot slivers) - zero tangents make 2D and 3D pixel-faithful to the bitmap. Also fixed: `ReadMask::onTimeChanged` was declared `(double, int)` while the timeline signal is `frameChanged(SequenceTime,int)` with `SequenceTime = int` - the old-style connect never matched, so per-frame sequence re-imports silently never fired (masked by the knob TimeChanged path round 1 gated; now the slot is spelled `(SequenceTime,int)` and skips playback seeks). Pen tooltips updated (thickness drives the 3D ribbon). New harness probe `tools/mask-tests/tracemask_check.py` (brush-only fill bbox, hollow 40/80px ribbons, extruded ribbon z-span, dash split; `mapChannel=Alpha` because the default Luminance misses a red fill), all five probes green, `07-verify` DONE_OK.
- **ReadMask: per-frame re-import gate + MaskToGeo creation crash (2026-11-26, user bug report)** - three reported defects, two root causes. (1) ReadMask re-imported on every timeline change: the File knob is `setAsInputImage` and `KnobFile::evaluateValueChangeOnTimeChange()` is true, so while the settings panel is open `Knob::onTimeChanged` pushes a value change carrying an UNCHANGED value with reason `eValueChangedReasonTimeChanged`, and `onFileKnobChanged` (which deliberately bypasses the Auto Rebuild gate for "a new source") ran `importFile` -> `removeImportedItems` + full re-parse. With Auto Rebuild off this wiped user edits on any scrub ("vectors snap back to place"), after Bake Sequence it deleted the baked curves and re-imported from the current frame's file, and for a static SVG it re-parsed + rebuilt the whole roto tree on every frame change (the "extreme lag"). Fixed by gating `onFileKnobChanged`: the TimeChanged reason is ignored (the timeline slot `onTimeChanged` owns per-frame sequence re-imports, already gated by Auto Rebuild + a resolved-path check) and a same-pattern write is not a source change (new `lastImportedPattern`); the Re-import button and real pattern changes still rebuild. (2) MaskToGeo crashed Natron on creation: the in-flight Geometry-group layout calls `makeDouble(this, KnobPagePtr(), ...)` and the copied helper lost TraceMask's `if (page)` guard, so `page->addKnob(k)` dereferenced a null page in `initializeKnobs`. Guard restored. Verified with the mask-tests harness (all four probes green, including the new `rebuild_gate_check.py`: edit survives a same-value File write with Auto Rebuild off, baked keys survive it, Re-import/pattern-change still rebuild) and `07-verify` DONE_OK.
- **TraceToMask: deferred Max Shapes import, Auto Re-trace off by default (2026-11-20, fourth round)** - two follow-ups from real use. Max Shapes edits now go through a zero-timer: the knob's valueChanged stack must not run the Roto rebuild (remove + re-add + evaluateChange) re-entrantly, and a spinner drag coalesces into one import; if a trace is running the request folds into that trace's follow-up instead of importing underneath it. Auto Re-trace now defaults OFF - tracing regenerates the shapes by design (user edits to traced shapes are wiped), so a rebuild must be an explicit Trace click, not a side effect of touching a knob; tooltip and plugin description updated. Harness re-run on the rebuilt renderer (b/w + bands + hole/MaskToGeo + reset + input-swap + bake + centerline + color + valve, IoU 0.9838): TRACE_CHECK DONE_OK, 07-verify DONE_OK.
- **TraceToMask: Max Shapes knob + 20x faster color k-means (2026-11-20, third round)** - selecting Color mode crashed Natron on a large photo. The math behind the explosion: k Colors does NOT mean k regions - each cluster's bitmap decomposes into one closed contour per CONNECTED region (plus one per hole), and photographic content scatters every cluster into thousands of anti-aliasing/texture speckles, so 4 colors on a photo means tens of thousands of contours. The valve is now a **Max Shapes** knob (Trace page, default 8): oversized traces are refused with the previous import kept, bake frames above it are skipped, and RAISING the knob imports the cached refused document without re-tracing. The stall that made the crash likely: the naive k-means ran every pixel against every center for all 8 iterations (2500x2500 x 4 x 8 = 200M distance evals - 30 s measured for 1600x1600); it now clusters a strided sample (<= 256k px) and assigns every pixel once against the converged centers - the same trace took 1.3 s. The trace's event-loop pump runs with ExcludeUserInputEvents so clicks cannot re-enter the trace/panel mid-import while the window keeps painting. Harness: valve + color checks green; TRACE_CHECK DONE_OK, 07-verify DONE_OK.
- **TraceToMask: bg fetch + import valve (2026-11-20, second round)** - the trace still froze the UI and a color-mode trace on a photo stalled then crashed. The plane fetch now runs on the worker thread too (the input's RoD is queried on the main thread and handed over as renderRoI's preComputedRoD; the worker does ParallelRenderArgsSetter + renderRoI + cleanupTLSForThread, the TrackMarker pattern), so the main thread only pumps the GUI and imports. Two guards: the project's autoSetProjectFormat is suppressed+restored around the off-main fetch (renderRoIInternal sets the project format from the reader only on non-main threads - it hijacked the format to the image's size and rescaled every downstream render), and an import valve (kMaxImportedShapes = 800): a photographic source decomposes into thousands of contours (the 600x600 noisy stress traced 21,876 paths) and importing that many Beziers - 2 internal nodes each - stalls the UI for minutes and can OOM, which matches the reported color stall+crash; oversized traces are refused with "too complex to import; raise Despeckle" keeping the previous import, bake frames above the valve are skipped, and the import itself is wrapped in try/catch (an exception escaping a Qt slot aborts the app). Harness: color-mode checks, a 900x900 smooth-blob color stress and the noisy valve check; TRACE_CHECK DONE_OK, 07-verify DONE_OK.
- **TraceToMask field fixes: stale-size traces, UI freeze, Reset (2026-11-20)** - first real use surfaced four issues. (1) Fit defaulted to Fit-to-Format so traces mismatched the image's size/aspect - the default is now Original Size, and Original/Custom anchor at the source plane's own bounds so traces sit exactly on the image. (2) After swapping to a bigger input the node "still worked in the 1st size": nothing re-traced on an input change, AND the fetch silently returned the OLD image - getImage outside a render action reuses the thread's leftover render TLS (frameArgs are never popped) whose node hash predates the edit, plus the RoI was clipped to the node's own RoD (the old shapes' bbox). Now the input's knobsAgeChanged/timeline mark a deferred zero-timer check (the input emits knobsAgeChanged before recomputing its hash), the knobs-age/RoD compare retraces, and the fetch follows the TrackMarker pattern (ParallelRenderArgsSetter + direct renderRoI over the input's own RoD + cleanupTLSForThread) - on the main thread, since from a worker thread the reader would hijack the project format. (3) Tracing froze the UI: the heavy compute (potrace/k-means/thinning) moved to the global thread pool behind a pumping event loop, the RotoContext import stays main-thread, and re-entrant edits coalesce into one follow-up trace instead of nesting (the likely crash). (4) New Reset button next to Trace removes all traced shapes. `tools/trace-tests` green incl. new input-swap/reset checks; `07-verify` DONE_OK.
- **TraceToMask: bitmap tracing that IS a Roto node (2026-11-20, `9644e2c47`+`bc629284f`)** - the ReadMask twin
  reverses the pipeline: a raster image goes in, real Roto BAczier shapes come out in the node's own RotoContext, so
  a logo/scan/rotoscoped matte becomes an editable layered mask that feeds the whole vector pipeline (viewer
  overlay, mask render, MaskToGeo -> Scene3D/Cycles). Backend: vendored potrace 1.16 (`libs/potrace/`, GPL-2.0+,
  Inkscape's tracing engine) behind `Dev/Mask/parsers/PotraceTrace`; three modes: **B/W** (binary outline, optional
  stacked threshold bands spanning [Threshold Low, Threshold] - darkest band traced first so brighter bands layer
  over it, each band its own sub-layer), **Color** (k-means clusters traced and stacked with their mean fill),
  **Centerline** (Zhang-Suen skeletonization into open Beziers - the neighbor ring
  dx/dy arrays were corrupted (a duplicated S slot instead of SW, three scrambled dy
  slots) so skeletons never collapsed, and rdpSimplify kept the whole polyline; the
  chain walk is degree-based with one curve per junction spoke, so a plus traces 4
  curves meeting at the centre). Holes import as **minus-operator** shapes (potrace
  contours punch like hand-roto; XOR toggle) - potrace's path `sign` stores the CHARACTERS '+'/'-' (not +-1) and
  `transformShape` originally dropped `VectorShape::compositingOperator`, both caught by the harness. Source page:
  Channel (luma/alpha/R/G/B), Invert, Pre-Blur, Threshold (+Low), Bands; Trace page: Despeckle (turdsize), Corner
  Threshold (alphamax), Curve Optimization + Opt Tolerance, Simplify; Trace / Auto Re-trace / **Bake Sequence**
  (keys every traced CP across [Bake From, Bake To] so a traced animation becomes project-native animated Beziers,
  topology-changing frames keep their keys, Auto Re-trace turns off after); Transform page mirrors ReadMask
  (Fit modes / Invert Y). MaskToGeo's flat fill is now **operator-aware**: minus/XOR contours reverse to CW so the
  nonzero-winding libtess union cuts holes in the geometry (extruded mode skips subtractive curves until CSG
  exists). Harness `tools/trace-tests/run_check.sh`: shape count/despeckle/y-flip/hole punch, bands nesting
  (200/120/60 px in 3 layers), mask IoU 0.984 vs the binary source, MaskToGeo hole-cut verified via
  `NATRON_SC_DUMP`, bake keys a marching rect across 3 frames.
- **SVG logo report: lost <use> replays, z-fighting unions, NaN faces (2026-11-19, `5f74c8155`)** - the W3C SVG logo (nested `<use>`, defs groups, arcs) exposed three defects. (1) `SvgParser::indexIds` paired every id with ANY end element, so a childless element (the `<use/>` of a group) truncated the enclosing id'd range and a `<use href="#svgstar">` replay lost every instance after the first nested use - the star imported 6 of 8 bars (each direction's duplicate gone). Fixed by pushing (id-or-empty) per Start and recording on the matching End; probe now shows all 13 shapes (8 bars + 2 base copies + 3 letters). (2) Main-walk styles replaced instead of inherited (a `fill="none"` on a group was ignored), and shapes with parsed fill alpha 0 imported as mask shapes anyway - both fixed; unknown fill keywords keep legacy behavior. (3) MaskToGeo flat fills (depth 0) tessellated each shape separately: the logo's 8 crossing bars and letters-over-base stacked coincident coplanar triangles (viewport z-fighting, raytracer double hits) and libtess seam vertices collapsed to identical float32 positions whose normals normalize 0/0 -> NaNs. Flat fills now union ALL contours in one nonzero-winding libtess polygon (matches the mask's paint-over semantics), sub-pixel duplicate contour points are dropped (0.02 px), and degenerate faces are suppressed (<1e-6 px^2; dump went 540 zero-area faces -> none measurable). Extrude mode keeps per-shape walls (so overlapping shapes extrude visibly) with the same cleaning. Verified with an offline rasterization of the `NATRON_SC_DUMP` mesh (clean silhouette, no stray geometry) and `tools/mask-tests` green; `07-verify` DONE_OK.
- **Overlay path stops at mask data pipes (2026-11-19, `f34e248a5`)** - the viewer overlay filter ("Only display overlays for the viewer render path", Preferences > Viewer, default on) walked every input of the viewed node, `MaskToGeo`'s mask connection included, so a ReadMask's roto curves drew over any 3D comp it fed through a mask-to-geometry pipe even though the pipe carries no image. New `EffectInstance::carriesOverlayPath(int)` (default true) is consulted by both overlay path walks (`ViewerTabPrivate::getOverlayTransform` / `getTimeTransform`); `MaskToGeo` returns false, so the 2D overlay no longer inherits into the 3D comp - the mask node still shows its curves when viewed directly or when reached through an ordinary 2D connection. `tools/mask-tests` green, `07-verify` DONE_OK.
- **MaskToGeo: mask shapes as 3D geometry (2026-11-18, `7aef51512`)** - the ReadMask companion (and it takes any Roto / RotoPaint): one image input, the node reads the source's RotoContext and emits every active Bezier at the requested time as real geometry - De Casteljau flattening -> libtess triangulation per shape -> one `MeshData` through the shared `MeshProvider` interface, so Scene3D, the 3D viewport, ScanlineRender and Cycles all read it. **World Scale** maps mask pixels to world units (default 2.0 = format height), UVs are mask pixel space, the flat shape lies in XY at z=0; **Extrude Depth** (default 0) adds a closed solid (offset cap + side walls). One PBR material with the same knobs as GeoBuilder. Animated masks work: the snapshot is keyed per (inputs hash, time) so a baked ReadMask sequence (or hand-animated roto keys) becomes animated geometry; nested roto layers (imported shapes live under file layers) are walked and de-duplicated by identity - a layer reachable twice used to stack two coincident shells, 2x the triangles. `supportsMultiResolution()` is true on purpose: ReadMask's RoD is the shape bbox, so the multi-res input gate would refuse the connection. Verification note: this box's headless renderers cannot be used as an oracle right now (Cycles returns firefly-only images and ScanlineRender black ones even for a reference ReadGeo cube), so the check rasterizes offline what the renderer actually received (`NATRON_SC_DUMP`) with the camera-exact projection: flat rect and rect+circle union IoU 1.000 at the mask coordinates, extrusion z 0..1.5 with the expected perspective enlargement, baked 3-frame sequence lands on frames 1/3 mask rects to 0.1 px. Harness in `tools/mask-tests/` (local-only).
- **Optical flow: VectorGenerator and TimeFlow (2026-11-12/15, `38a654919`..`53544a521`)** - two new Time nodes on one shared, dependency-free motion estimator (`Engine/Dev/PostFX/FlowCore`). **VectorGenerator** turns footage into motion vectors in the layout VectorBlur reads, with Temporal Smoothing to steady them from frame to frame. **TimeFlow** retimes a clip (constant Speed or an animatable Source Frame curve) by moving the two nearest source frames along their motion instead of dissolving them; a two-direction consistency check finds covered and uncovered areas and takes those from the frame that can see them. Optional inputs: **Vectors** (supplied backward vectors or a renderer velocity pass) and **Matte** (the foreground and background are then solved and rebuilt as two layers, which removes the double outline at a moving object's edge). Measured on a ScanlineRender checker sphere with exact answers: vectors 0.31 px mean error against the Velocity pass (Fusion Optical Flow at defaults 0.75 px, OpenCV DeepFlow 0.85 px on the same frames); in-between frames at half speed 35.0 dB against 21.9 dB for a dissolve. Middlebury training pairs: 0.42 px mean. Test tools in `tools/flow-tests`. Linux CI green (compile and start-up). Not yet tried on real footage; one foreground layer per matte.
- **Gaussian splats: ReadSplats and SplatRender (2026-11-14/15, `50d3731c3`..`77cbf06a8`, merged `1449b4eec`)** - 3D Gaussian splat (3DGS) scans can be loaded, placed and rendered. **ReadSplats** reads the binary `.ply` the standard trainers write, `.splat`, and `.spz` versions 1 to 3, with a Transform tab (Y Down for COLMAP-trained scenes), a Crop tab (box or sphere, minimum opacity, maximum size) and a choice of how much view-dependent colour to keep in memory. The 3D viewport and ScanlineRender show the scan as a **point preview** (one round point per splat, cached on the GPU) for lining it up against cameras, plates and geometry. **SplatRender** (wgpu, needs `NATRON_FASTVOLUME`) renders the real picture: soft blended splats with view-dependent colour, the same camera maths as ScanlineRender so the two line up (within 0.06 px), up to eight scans per node, motion blur and true depth of field by accumulation, and Depth, NearestDepth, world_position, Pref, Normal, Velocity and SceneMatte AOVs. Its Depth plane feeds LensDefocus directly. One GPU device is shared by all SplatRender nodes and nodes on the same scan share one uploaded copy. Measured on an RTX 2080 at 1920x1080: 56 ms per frame for a 1.16M-splat scan, 115 to 175 ms for 10M synthetic splats. Headless checks in the feature work: reader 57/57, renderer core 66/66, ScanlineRender preview 34/34, SplatRender 92/92; Linux CI green on the merge (compile and start-up only, no GPU render there). Not done: `.spz` version 4 (needs zstd), `.ksplat`, splats in Cycles / FastVolumeRender / ParticleInstance. Known: a ReadSplats under a Group3D follows the group in the viewport and in SplatRender but not in ScanlineRender.
- **ParticleInstance: Hide Instanced Geo (2026-11-04, `baa8cdf6a`)** — the source geometry on the geo inputs no longer shows at its own place in the scene, only through its instances (new Instance-page toggle, default on; off keeps the source visible; a disabled instancer hides nothing). One rule for every consumer: `ParticleInstance::collectHiddenPrototypes` feeds `SceneGraph::rebuild`'s direct-disable pass (3D viewport, CyclesRender, pass node, FastVolume) and ScanlineRender's `extractGeometries` takes the same set. Headless check `tools/particle-tests/run_hide_proto_check.sh`.
- **Cryptomatte, end to end (2026-11-03/04, `1356055b6`..`3266d552c`)** — new `Cryptomatte` decoder node (Keyer: layer selector, matte list by name or hex ID, viewer picking, manifest from the EXR header or a sidecar, Nuke-style panel) plus Cryptomatte output from CyclesRender and the pass node: CryptoObject / CryptoMaterial / CryptoAsset and a user-named **CryptoCustom** layer (Cycles fork `689977518`, `CRYPT_CUSTOM`), a Cryptomatte page on every 3D node (Crypto Asset / Crypto Custom, inherited down Group3D), **Crypto Per Instance** on ParticleInstance (`<node>/<index>` IDs), manifests in-graph and in the saved multi-layer EXR header. Checks: decoder 9/9 against Blender's reference file, encoder 16/16, Blender's compositor decodes our EXR identically (2/2). Plan and progress log in `CRYPTOMATTE_PLAN.md`.
- **Material tab live in one-mesh mode, first-load knob-mirror seed, Re-build Materials sizing (2026-10-29)** — (1) ReadGeo's single-mode merged slot providers (`getMergedMaterialProvider`) now return `RGMergedSlotMaterialAdapter`: the file material's maps/face colors stay per-slot, but the node's Material-tab scalars (base color, roughness, metallic, specular, transmission, ior) layer over the file's LIVE once the scalar knob mirror diverges from `activeFileMaterial()` (`materialKnobsOverrideActive` → `materialScalarsMatchFileAt`, time-aware) — a knob drag takes over, dragging back to the file values restores the file-faithful look; multi-emit keeps its per-entry file-material contract. The diffuse texture keys off its OWN check (`textureKnobOverrideActive`: the texture knob differs from the active file material's diffuse map) — a first cut keyed it off the scalar divergence and a roughness drag painted EVERY slot with the active part's texture (user report: "dragging anything on material tab breaks textures"). This also fixed a pre-existing regression the A/B exposed: on a fresh instance the FIRST load never seeded the mirror (empty `loadedFilePath` → `replacingFile` false; factory knobs never matched the file material) — the seed rule now also fires when `materialKnobsAtDefaults()`, so a fresh node's default render is again byte-identical to the file material's (and to multi-emit). (2) Gui: long-label text KnobButtons (> 12 chars, the Re-build Materials pattern) take an Expanding/Fixed size policy so the panel layout cannot squeeze them. Verified headless (A/B renders: default SHA-identical to the pre-fix build and multi-emit `1558c783dbe8cbc5`; roughness 0.2 changes shading only `cd8d728e` vs the broken all-one-texture render `92d9cbcb`; `tools/geoio-tests/probe_matknobs.py` — snapshots the PNG before exit because the interpreter-mode exit render races teardown and truncates the output ~50% of runs); `build.cmd 07-verify` DONE_OK (the phase's per-plugin checks now grep the RESULT CHECK lines — the raw host log stopped printing registration lines and false-negatived a healthy install).
- **Viewport GPU-cache face colors, Transform3D pivot parity, material-knob snap-back, stale-bbox (2026-10-28, `e4970f1f8`)** — (1) the viewport's GPU mesh-cache fast path drew every merged-mode mesh flat grey: baked per-face file colors (rotcube) never reached the shader and archive entries fell back grey too; the cache now uploads a per-corner color VBO, the shader gains a color mode bit, and the fallback tint carries the entry's file material color (fixes the washed/no-lighting material look, the greyscale rot_cube faces, and the single/multi brightness gap in the viewport). (2) SceneGraph's rotationPivot re-compose pass rebuilt the group matrix from the raw knobs, stomping `getLocalMatrix`'s Pivot X/Y/Z sandwich and dropping the axis input — a Transform3D with a user-set pivot rotated about the wrong point; the pass now re-composes pass 1's matrix around the rotationPivot instead. (3) a same-file reload (mode flip / Object change / Reload / project open) re-seeded the material knob mirror from the file, snapping dragged Roughness/Specular sliders back to the loaded values; the mirror now re-seeds only on a real file swap or while the knobs are still in sync with the file material (`materialKnobsMatchFile`). (4) `rgAbcMeshAt`'s animated-vertex rewrite missed the `bumpMeshVersion` stamp the ReadAlembicArchive port carries — the viewport's mesh cache and group-bbox caches served a stale frame (stale bounding box after loading another model / per frame). Plus: the Re-build Materials button moved to the Material tab, next to the material knobs it builds; debug traces (NATRON_DEBUG_GEOIO / NATRON_DEBUG_SC): group transform dump, scene-graph world propagation, Cycles per-object world matrix, CYCMAT transmission/ior.
- **Mode parity: bbox, pivots, sequence frame mapping (2026-10-26, `b47e4d318`)** — single-mesh
  pivoted at the world origin while multi-emit pivoted at the content centre; the single node
  drew no real-bounds box; and sequences mapped raw filename numbers onto the timeline (a
  RealFlow export starting at 00002 began at frame 2 while the same sim as a single abc began
  at 1). All unified: rotationPivot (bbox-centre default) works in every branch including
  Group3D (new knob + SceneGraph pivot pass — rebuilt-materials trees match), the single node
  draws the real-bounds dashed box, and sequence evaluation starts its FIRST file at frame 1
  (`GeoSequenceInfo::evalFrame`, frameOffset shifts; also honored on single-file abc now).
- **Single/multi mode parity: placement, brightness, file materials (2026-10-26, `bce4eeb58`)** —
  three mismatches when toggling Output Single Mesh, all now exact-pixel-equal headlessly:
  single-mesh abc composed only the direct parent xform (deep hierarchies landed elsewhere per
  mode — now the full chain, `composeAbcXformChain`); multi-emit no-material fallbacks hardcoded
  0.7 grey vs single's Base Color knob 0.8 (~6% brightness gap — now knob fall-through);
  one-material files skipped face-color baking and Cycles shading used the knob-mirror instead
  of the file material (>= 1 distinct material now bakes face colors for the viewport and takes
  the per-slot file-material path in Cycles).
- **Multi-emit: growing-topology single-file .abc was frozen at the start frame (2026-10-26,
  `ba7beb5bc`)** — RealFlow stitched meshes (topology grows every sample) played in single-mesh
  mode but multi-emit showed a static first frame: the multi engine's vertex pre-load dropped
  every sample whose vertex count differed from sample 0. The parse now peeks per-sample vertex
  counts and picks the animation model — constant topology keeps in-place interpolation;
  varying topology stores a full standalone payload per sample, served nearest-sample
  (mirroring the single-mesh `abcVaryingSamples` model). The multi sample-0 reader also moved
  onto the hardened `readMeshArrays`/UV-expansion helpers.
- **RealFlow single-file .abc load crash (2026-10-26, `ec3f200e1`)** — loading a RealFlow
  stitched-mesh Alembic (topology grows every sample, 814 → 127871 verts over 49 samples)
  crashed Natron with an access violation ~1 run in 2. The varying-topology pre-load in
  `loadAlembicGeo` served malformed samples unguarded: the edge builder in `readMeshArrays`
  walked the face-index array with an unvalidated running offset (wild reads past the mmap'd
  Ogawa arrays + unbounded edgeIndices growth), and per-sample UVs went through
  `IV2fGeomParam::getExpanded`, which trusts the index array blindly. Both are now bounds-
  checked (`readAlembicUvParamSel` expands indexed UVs manually, bad indices → (0,0));
  a `[RG-ABC2]` stage tracer (NATRON_DEBUG_GEOIO) remains for future abc debugging.
- **Toggle-drift: root transform double-applied after Output Single Mesh flips (2026-10-26, `8b646be5e`)** —
  the core bugset #2/#5 defect: scale/orientation mismatch between single-mesh and multi-mesh modes
  that appears only after sequential mode toggles, never on fresh load. `GeoArchiveRuntime::bakeMeshWorld`
  (multi-emit's Bake Transforms knob) bakes entry world matrices into the eval payloads, with multi
  emitters attaching identity locals; the single-mesh merged path applies `worldMatrixAt` itself. The
  flag leaked across mode flips (`clear()` didn't reset it, `loadSceneGeo` never set it), so a
  single-mesh load after a multi-emit load evaluated world-space payloads AND multiplied
  `worldMatrixAt` again — the file's root transform twice (cobra: 90° orientation flip; scaled roots
  would scale quadratically). Fixed: `clear()` resets the flag, `loadSceneGeo` pins it false, and
  `buildSceneSeqFrame` no longer enables the post-pass (its runtime also feeds only the merged build).
  Toggle probe (single,multi,single,multi,single): all five renders byte-identical.
- **Archive Contents tree visibility now tracks the mode live (2026-10-26, `99a694c6b`)** — bugset #4
  follow-up: the tree hid in BOTH modes after the first construction-time gate (the settings panel
  stays alive across knob toggles). `ArchiveTreeWidget::updateModeVisibility()` now runs at
  construction and on every `archiveReloaded()` (a mode flip re-loads and emits it): hidden in
  single-mesh mode (dual-interface ReadGeo), shown in multi-emit and in pure archive nodes.
- **UV-less meshes truncated to one triangle in Cycles + merged face-color double-apply (2026-10-26, `65dc14417` + `6c41383bc`)** —
  bugset #5 (AnimatedMorphCube.glb): the mesh rendered an empty transparent frame in BOTH output
  modes. Cause 1: the per-vertex-UV crash fix (`ab7ec9436`) added `if (!hasUV) break;` after each
  face's triangulation in the mesh sync — intended to stop UV processing once a malformed
  per-vertex UV set was dropped, but it fires for every UV-less mesh and exits the face loop after
  the first face, so the whole mesh reached Cycles as a single triangle. Fix: remove the break
  (the malformed case already breaks the inner loop and clears the UV set). Cause 2 (surfaced by
  cause 1's fix): single-mesh mode then rendered ~1.7x darker than multi-emit because the merged
  mesh baked the part's file-material baseColor onto its face corners while the node-level knobs
  mirror the same material — the Cycles fallback shader applied the color twice (base 0.604 ×
  baked 0.604; with no diffuse texture the face-color multiply connect lands, unlike the textured
  case where the "input already connected" guard drops it). Fix: `geoBuildSceneMeshCore` bakes
  face colors only when the merged build spans >1 distinct file material, and the single-part
  branch never bakes. Multi-material files keep the previous behavior exactly. Verified: morph
  cube single vs multi pixel-identical (lit 32400==32400, was 0/0); `readgeo_bugset_repro.py`
  battery all green (bug1 5597==5597, bug2 3743==3743, bug3 unchanged).
- **Single-mesh mode now serves the file material's PBR maps (2026-10-26, `04d48fedc`)** —
  bugset #2 (cobra-concept.glb): Output Single Mesh ON rendered ~2x darker than multi-emit with
  crushed highlights (mean luma 3.54 vs 6.37; AOV max 0.17 vs 3.65) while the texture, UVs,
  geometry, and every printed material scalar matched. Root cause: the merged path builds its
  Cycles shader from ReadGeo's node-level MaterialProvider, whose map getters all inherited the
  base-class empty defaults — the glTF material's metallicRoughness texture (per-texel
  roughness/metallic) and normal map were silently dropped, shading fell back to the scalar knob
  factors (rough=1, metal=1 = full-rough metal), while multi-emit entries read the same
  `GeoImportMaterial` through the entry adapter and wired every map. The knob mirror
  (`applyImportedMaterialKnobs`) only carries scalars + the diffuse path, and `[CYCMAT]` doesn't
  print maps, so the logs looked identical while the shaders differed. Decisive experiment:
  `NATRON_CYCLES_NOTEX` A/B — flat renders also differ massively (single max 1.42 vs multi 22.98),
  proving the divergence is the map wiring (it also cleared a false lead: the merged shader's
  `geo_face_color` multiply connect is dropped by Cycles' "input already connected" guard — stock
  `ShaderGraph::connect` DROPS the new link — but that dead multiply is brightness-neutral for
  white baked colors; `NATRON_GEOIO_NO_VCOL` A/B showed no visual effect). Fix:
  `ReadGeo::activeFileMaterial()` resolves the same file material the load-time knob mirror used
  (selected part's material, else the first part carrying one) and the normal/roughness/metallic/
  opacity map getters serve it, matching the entry adapter incl. the `ormMetallicEnabled` MR-blue
  rule. Files without maps are unaffected. Verified: cobra single vs multi pixel-identical (max
  channel diff 0); `readgeo_bugset_repro.py` battery all green (bug1 5597==5597 unchanged,
  bug2 3743==3743, was 3246 vs 3743; bug3 unchanged). Harness gotcha recorded in TODO:
  `bg3c_cobra.py`'s `BG3X_SINGLE` defaults to 1 when unset.
- **Merged single-mesh Cycles per-face materials actually reaching the triangles (2026-10-26)** —
  the 2026-10-25 per-face-material plumbing (`f8096803c`) built the right data but the merged render
  still showed one texture on every part (mixamo.fbx: the Shoes texture on shins/shorts/torso/hands).
  Root cause: `Node::set_used_shaders()` **steals** the caller's `ccl::array` buffer
  (`Node::set_if_different` → `array::steal_data`, cycles/src/graph/node.cpp:896 — stock Cycles
  behavior; upstream callers never reuse the array), so `syncSceneWithCamera`'s post-call re-check
  `if ((int)merged_used_shaders.size() > 1)` saw 0 and the per-triangle loop fell into the
  hardcoded-shader-0 fallback — all 35196 triangles bound to slot 0 (the fallback material carrying
  the Shoes knobs; the shoes rendered "correctly" by accident). Solo renders were immune because the
  single-shader path never re-reads its array after the call. Fix: capture `mergedUsedCount` before
  the `set_used_shaders` call and gate the per-triangle `add_triangle(..., merged_triSlot[t], ...)`
  loop on that captured count (CyclesRenderer.cpp). Diagnosis instrumentation (all `NATRON_DEBUG_SC`-gated)
  kept: `[CYCSLOT]` slot/used_shaders/pointer prints + MGAT per-slot faceRanges + shader-array
  read-back + fallback-path note. Verified headlessly: `readgeo_bugset_repro.py` all legs ok with
  bug1_single lit=5597 == bug1_multi lit=5597, and the render shows skin shins + correct sneakers
  (`tools/geoio-tests/out/bugset/bug1_mixamo_fbx_single_f0001.png`). LESSON: Cycles socket-array
  setters consume the source array — never read it after the call.
- **Per-face file materials on the merged mesh + stale-material reset + tree refresh signal (2026-10-25/26, `f8096803c`)** —
  the 2026-10-25 evening bug-set fixes, recovered and verified 2026-10-26 after the session died mid-verification.
  (1) ReadGeo's merged single-mesh output of a multi-material file (e.g. mixamo.fbx, 7 parts) now shades per part in
  Cycles: `MeshData::faceMaterials` (per-face slot parallel to `faceCounts`; empty = single-material mesh),
  `ReadGeo::getMergedMaterialCount/Provider` (distinct file-material table, first-use order, `_meshMutex`-guarded),
  and `CyclesRenderer::syncSceneWithCamera` builds one shader per slot (slot 0 = node-knob fallback) with
  per-triangle shader indices matched to the fan-expansion triangulation order (`[Cycles MGAT]` debug gate); a
  connected Material3D input still overrides the whole node. (2) `ReadGeo::resetMaterialKnobs` — a newly loaded file
  without a material resets the material knobs and clears `textureFile`, so swapping e.g. mixamo.fbx to a
  material-less liquid sequence no longer renders the previous file's texture (verified state-level both directions).
  (3) `archiveReloaded` Q_SIGNAL on load/mode flip/Reload so ArchiveTreeWidget refreshes on the unified node.
  NOTE: pixel-verifying the swap headlessly is BLOCKED by the stale-re-render defect (TODO (f) — a CyclesRender node
  serves its first render's pixels for later renders in the same session); the swap is verified via knob/info
  readback instead (`tools/geoio-tests/readgeo_bugset_stalemat.py` pattern, one-shot scripts + `test-watchdog.ps1`).
- **ReadGeoArchive node REMOVED — hidden plugin-ID alias keeps old projects (2026-10-25, user decision)** —
  the scene-graph archive reader is gone; the unified ReadGeo uber-node (Output Single Mesh knob, phases 1-3) is
  its only replacement. Compat path: `registerBuiltInPlugin` gained a `pluginIDOverride` parameter and ReadGeo is
  registered a SECOND time under `PLUGINID_NATRON_READGEOARCHIVE` (deprecated + internalUseOnly — invisible in
  menus, creatable only from old project loads / Python). A serialized ReadGeoArchive node is knob-for-knob a
  subset of ReadGeo's knobs, so `loadKnobs` restores it directly; the one behavioural difference is resolved in
  `ReadGeo::isMultiEmit` — when the knob is absent (old project, it never knew the knob) the node keys on its OLD
  plugin ID and defaults to hierarchy multi-emit instead of single-mesh. `ReadGeoArchive.{h,cpp}` deleted; the
  format loaders (ReadGeoArchiveFbx.cpp / ReadGeoArchiveGltf.cpp) stay — they also serve the uber-node's
  multi-emit dispatch. ReadAlembicArchive stays registered untouched (.abc legacy parity reference; the uber-node
  never aliases it — abc has no material story in multi-emit). Verified: all five geoio batteries DONE_OK — every
  parity check against the alias is bit-identical (glb/fbx/spider single+multi 0.0000); the universal battery's
  ARCH_LEGACY cases now test the alias on purpose. Historical NODE_REGISTRY entry kept in place under the
  REMOVED status.
- **Alpha cutouts: opacity maps + texture alpha wired for FBX AND glTF (2026-10-23, headless-verified)** —
  the last gap from the morning's material fixes: `GeoImportMaterial` had no alpha/opacity mapping at all, so
  Mixamo's hair/eyelash masks were ignored by both import paths and glTF BLEND materials rendered solid.
  (1) **ReadGeoImport.h**: `GeoImportMaterial` gains `opacityMapPath`, scalar `opacity` (1 = opaque) and
  `textureUsesAlpha` (base-color texture's own alpha drives the cutout).
  (2) **ReadGeoArchiveFbx.cpp**: ufbx leaves `pbr.opacity` EMPTY for FBX-Phong (its mapping tables have no
  opacity channel — verified with the standalone probe); Mixamo serializes the "..._Opacity" masks under the
  legacy `TransparentColor` property instead (`fbx.transparency_color.texture`, factor 1.0 = opaque). The
  mask stages as an OPACITY map (white = opaque, no invert — same legacy convention that gives
  TransparencyFactor 1.0 = opaque; reading it as transparency would vanish the hair where the asset's Blender
  glTF export renders strands opaque). Gated to builtin shading models (UNKNOWN/LAMBERT/PHONG/BLENDER_PHONG);
  genuine PBR FBX shaders map nothing until a file actually needs per-shader opacity handling.
  (3) **ReadGeoArchiveGltf.cpp**: `base_color_factor[3]` becomes the scalar opacity; `alphaMode != OPAQUE` +
  a diffuse texture ticks `textureUsesAlpha` (glTF packs the alpha into the albedo — Mixamo's
  "Remy_Hair_Diffuse-Remy_Hair_Opacity" export). glTF textures carry STRAIGHT alpha, which surfaced a latent
  wrongness: Cycles set `IMAGE_ALPHA_ASSOCIATED` whenever usesAlpha was on (correct only for Card3D's baked
  comp input) — a new `MaterialProvider::getMaterialTextureAlphaPremultiplied()` flag (default false, true for
  the baked img inputs of Card3D/Cube3D/Cylinder3D/Sphere3D) now picks the interpretation.
  (4) **MaterialProvider**: `getMaterialOpacity(time)` scalar (default 1.0); **CyclesRenderer** alpha assembly:
  opacity map > base-texture alpha > scalar, scalar multiplies a linked alpha (Math multiply) and sets bare
  Alpha when nothing is linked. (5) **Material3D** gains a `textureUsesAlpha` ("Diffuse Uses Alpha") tick so
  the Re-build Materials mirror reproduces packed-alpha glTF cutouts (ReadGeoArchive sets both
  `opacityMapFile` and the tick); **EntryMaterialProvider** exposes opacityMapPath/opacity/textureUsesAlpha.
  Verify: rebuild + 06-install, A/B @ f249/8spp — FBX and GLB both render feathered hair wisps + eyelash/brow
  cutouts (`out/mixamo_glbcmp/{fbx,glb}_op_f249.png`, ear visible through the hair gap in the FBX; CYCMAT log
  shows GLB packed textures texA=1 and FBX hair/eyelash opMap=1, all op=1.0). Also closes the "GLB a bit
  darker" delta: identical staged texture pixels + Blender's own glTF KHR_specular re-interpretation
  (FBX specular 1.0 → glTF 0.5) explain the old ~5% offset — conversion artifact, not an engine bug.
- **FBX materials: transmission gating + full map staging; Cycles packed-MR factor multiply (2026-10-23, headless-verified)** —
  side-by-side A/B of the same Mixamo asset loaded as `.glb` vs `.fbx` (`tools/geoio-tests/glb_fbx_ab.py`,
  renders in `tools/geoio-tests/out/mixamo_glbcmp/`) exposed three FBX material-mapping defects that the
  10-22 "resolved" verdict missed (its blessed render was the defect: whole-body black glass), plus a
  spec-conformance bug in Cycles itself. Ground truth came from a standalone ufbx probe compiled against
  the vendored lib with the importer's exact load options (`%TEMP%\opencode\ufbx_mats.c`): all six Mixamo
  materials are `UFBX_SHADER_FBX_PHONG` with embedded diffuse + specular + gloss + normal maps.
  (1) **mapUfbxMaterialArc (ReadGeoArchiveFbx.cpp)**: ufbx's `use_blender_pbr_material` conversion copies the
  legacy FBX `TransparencyFactor` into `pbr.transmission_factor` where 1.0 means OPAQUE (pre-2011 FBX semantic,
  not a glass knob) — piping it into `transmission` rendered every FBX-Phong asset as black translucent glass
  with fireflies. Transmission now only maps for genuine PBR shading models; builtin
  `UNKNOWN/LAMBERT/PHONG/BLENDER_PHONG` stay opaque. All-zero emission colors no longer force emission strength 1.
  (2) The gloss and normal maps were silently dropped (only diffuse staged) — now staged via
  `resolveUfbxTextureArc` into the existing metallicRoughness/normal map paths.
  (3) **New `GeoImportMaterial::ormMetallicEnabled` tri-state (ReadGeoImport.h)**: FBX stays false unless the
  file declares metalness (`features.metalness.enabled`) — legacy gloss maps no longer enter Cycles'
  metallic B-channel wiring (the half-metal washed look); consumed by ReadGeoArchive's
  `EntryMaterialProvider::getMaterialMetallicMapFile` and the Re-build-Materials knob mirror
  (ReadGeoArchive.cpp, both `setFileKnob("metallicMapFile", ...)` sites). GLB/OBJ paths unaffected (default true).
  (4) **CyclesRenderer.cpp createMaterialShader** (user-picked "spec/Blender-correct" target): the glTF spec says
  metallic = metallicFactor × MR.B and roughness = roughnessFactor × MR.G — the wiring REPLACED the scalar,
  so Blender-exported non-metal assets (metallicFactor 0 written, MR texture still carries B=1) rendered full
  copper metal in Natron. When the same file is staged as both roughness and metallic maps (packed MR texture
  detection by path equality), the Separate-Color G/B outputs now go through Math-multiply nodes by the scalar
  factors; standalone grayscale maps keep Material3D's documented "map overrides slider" behavior.
  Verify: rebuild + `build.cmd 06-install`, A/B re-render @ f249/8spp — GLB dark-metal pixel-mean
  (41/31/23) → dielectric (90/79/65) alongside FBX (94/77/61), both matching Blender's own render of each
  format (10-21 `bl_ref_*` ground truth);   pre-convergence GLB look kept as `out/mixamo_glbcmp/glb_f249_v1metal.png`.
  The opacity-map gap described below was closed the same day (see the following entry).
- **ReadGeoArchive: rig-toggle shading fix (2026-10-20, headless-verified)** —
  unticking the rig subtree in the archive tree re-shaded every mesh entry (much brighter in
  the 3D viewport; in Cycles textures toggled on/off). Cause: `getEntryMaterialProvider` used
  the incoming VISIBLE entry index directly into the full node list — once `/mixamorig:Hips`
  (74 skeleton transforms in the sample) dropped out of `visible`, mesh visible-indices shifted
  and entries shaded with whatever material sat at that full-list position, falling through to
  the node-level material (ReadGeoArchive's documented first-PBR fallback). Fix: remap the
  visible index to the stable FULL node index before the lookup and key the per-entry adapter
  cache `entryMaterials` by the full index — hiding entries can never change shading, whichever
  subtree is ticked. All other visible/full consumers were already consistent (`getSceneNodeAt`,
  `getMeshDataAt`, `getEntryWorldMatrix` map internally; Viewport3D + CyclesRenderer pass
  `SceneNode::archiveEntryIdx` in visible space). Headless verify
  (`tools/geoio-tests/readgeo_rigshade_verify.py`, byte-exact): deterministic base render x2,
  rig-visible vs rig-excluded Cycles renders identical after the EXR `capDate` timestamp is
  zeroed (the one differing byte between otherwise-identical files); mesh count intact under
  the filter, silhouette unchanged. Regressions inherit the 10-20 morning pass — same binary.
- **Mixamo FBX round: skinning scale + dead animation + archive bounding box (2026-10-19, user-verified)** —
  three fixes from one user report on a Mixamo-exported animated FBX (`tools/geoio-tests/assets/mixamo.fbx`).
  (1) **Skeleton/mesh scale mismatch (~10×/100×)** — ufbx produces skinned vertices in WORLD space
  (unit/axes normalization baked in) while the entry geometry and every downstream transform
  (node chain, Uniform Scale, SceneGraph) compose in GEOMETRY space, so the ×100 cm normalization
  leaked into the skin path only. Fix `c3d7b47d7`: the FBX entry builder remaps ufbx world-space
  skinned vertices to geometry space, so skin output composes through the same chain as the rest
  pose. User-verified: scale matches.
  (2) **Animation not playing (static T-pose on scrub)** — ufbx's `scene->anim` is the DEFAULT
  stack ("Take 001"), and Mixamo exports ship it EMPTY (zero channels); the real clip lives in a
  second `mixamo.com` stack (0–19.17 s ≈ 460 frames @ 24 fps). Every evaluation returned the rest
  pose. Fix `0eda3123b`: the loader picks the stack carrying actual channel content
  (content-based, no name special-casing) and the evaluator drives it; the Info string reports the
  real frame count. User-verified: scrubbing poses the figure (the sample clip is subtle-motion —
  world sway ~0.1 m, don't expect large movement).
  (3) **Archive bounding box** — the fixed ±2 marker cube was `drawGroupNode`'s box on the archive
  root and intersected the figure. Fix `f12dadbb8`: ReadGeoArchive gains a **Show Bounding Box**
  knob (default ON) drawing a dashed box around the real union of all mesh entries at the current
  frame (tracks the posed figure); disabled → hidden. Group3D keeps its legacy marker box.
  Regressions clean (glTF controls, morph cube, f_arch, spider); fresh exe staged in
  `Natron-install` for the user GUI pass.
- **Morph targets / blend shapes on the shared archive engine (2026-10-17)** —
  glTF per-primitive POSITION-delta targets plus `weights` animation channels (the flat SCALAR
  output accessor is re-strided by target count at parse so all targets of a key interpolate
  together), FBX blend shapes evaluated live inside ufbx per frame, and `applyGeoMorphSet`
  applied at both base and per-frame def evaluation. Sparse storage: a dense glTF target accessor
  is expanded to index/delta arrays; normals-only (empty) targets stay in the list to keep weight
  indexing aligned; names come from cgltf `target_names` ("target N" fallback); rest weights
  follow the glTF spec (node weights win over mesh defaults). This rides with the
  `getMeshData` immutable-snapshot change (G1 copy-on-read, `2cd63abc8`) that in-place morph
  application motivated. Verified in the 3D viewport and via ScanlineRender (AnimatedMorphCube.glb
  renders and animates correctly). **KNOWN PROBLEM, deferred to the Cycles backlog by user
  decision:** the same file renders blank through CyclesRender — DISTANCE-DEPENDENT (renders
  at <=1.5 m camera, zero pixels at 6 m) with the ccl object verified sane after sync; the
  poison is inside Cycles' geometry/BVH/device path. Full evidence + diagnostic instructions
  live as the known-issue entry in TODO.md's Cycles Renderer section.

- **User morph-weight knobs + rigid-morph routing fix (2026-10-18)** — ReadGeo and
  ReadGeoArchive gained a per-target **Morph Weight** knob set (dynamic `morphW<i>` knobs,
  created at load, labels from the file; keyframable), a `Use File Morph Weights` toggle
  (default on = file animation/rest weights), and a hidden `morphNames` serialization knob
  that lets `onKnobsAboutToBeLoaded` recreate the knobs BEFORE loadKnobs so saved values +
  keyframes restore by name. Override plumbing: `GeoMorphSet::id` (parse-assigned stable set
  ids) + `GeoArchiveRuntime::morphOverrideWeights`, consumed by both evaluators (dump shows
  the consumed weights under NATRON_DEBUG_GEOIO). Also fixed a pre-existing gap:
  `ReadGeoArchive::getMeshDataAt` early-returned the rest mesh for RIGID morph-carrying
  entries (the common no-skeleton rig) — morph-carrying rigid meshes now route through the
  frame cache like skinned ones (likely also fixes the standing "weights-only animation
  renders nothing in archive chain mode" bug, GUI verification pending). Verified headlessly:
  override (1,0)/(0,1) vs file weights change the consumed `w=[...]` and the merged bbox
  (z-max 0.56 file / -0.89 / +1.0) on AnimatedMorphCube.glb through BOTH nodes
  (`readgeo_morphknobs_test.py`). User GUI pass 2026-10-18 (rebuilt exe): morph cube renders
  in 3D viewport, ScanlineRender AND CyclesRender; morph-weight knobs usable, and the
  override path user-verified the same pass (toggle off + drag weights, both nodes, all three
  render paths). The earlier
  "Cycles always blank" observation was confounded by a stale staged exe — see the updated
  known-issue entry in TODO.md.
- **Per-entry file materials (2026-10-15, user report: the roundtrip rotcube
  imported from Blender showed one flat color, not the six randomized side
  colors)** — the roundtrip test (Blender 5.2 → FBX → Natron, scripts in
  `tools/geoio-tests/roundtrip/`) exposed that every mesh entry of a
  ReadGeoArchive shaded with the node-level material — the file's FIRST PBR
  material — so a six-material cube rendered single-colored. The archive
  parse already carried per-entry materials (`GeoArchiveMeshData::materialIndex`);
  they just weren't consumed. New `ArchiveProvider::getEntryMaterialProvider`
  (default nullptr): ReadGeoArchive returns an immutable per-entry adapter
  (`EntryMaterialProvider`) over the entry's `GeoImportMaterial` snapshot —
  base color, roughness, metallic, specular, emission, transmission, IOR,
  diffuse map — cached per entry, reset on reload, safe against reload during
  render (shared_ptr snapshot). CyclesRenderer's mesh branch assigns the
  entry material per object (precedence: downstream/per-pass override >
  GeoMaterialOverride > **entry material** > node material); Viewport3D's
  mesh fill tints with the entry's base color (lit: color × face factor,
  flat: plain color) instead of the fixed grey. Verified headlessly through
  Cycles: the rotcube's sampled face hue shifts across frames as the cube
  rotates (R-dominant → G-dominant → mixed); Avocado's embedded texture and
  the full battery regress clean.
- **Filtered-parent fold + panel polish (2026-10-15, user feedback round)** —
  **ReadGeo's Info knob reverted** (it had been switched to a multi-line label
  unasked — an expanding QTextEdit that ate the File page; back to the plain
  single-line string). **ReadGeoArchive's Info is now genuinely compact**:
  single-line LABEL mode renders the value as plain text in the row's label
  column — no field box, no reserved vertical space (the multi-line attempt
  reserved a tall expanding box) — with a shortened one-line summary
  (`72 entries (39 xform + 33 mesh), 72 shown | FBX | ~88f anim`).
  **Chain-composition bug (both archive nodes, the likely cause of a
  user's FBX mis-assembling unless baked):** when an entry's direct parent was
  filtered out (tree uncheck / glob / excludedPaths), the child attached to
  the ARCHIVE ROOT, dropping every transform above the filtered parent — the
  subtree rendered unassembled. ReadGeoArchive and ReadAlembicArchive now
  attach to the nearest VISIBLE ancestor and fold each filtered
  intermediate's local into the entry's local, so the SceneGraph chain
  composes exactly the world `worldMatrixAt` / `getEntryWorldMatrix` already
  computed (they always walk the full chain). Bake Transforms stays default
  OFF — with the root-normalization + fold fixes the chain path is the
  structural default; bake remains the escape hatch until any file still
  failing is diagnosed.
- **FBX root normalization leak — the archive/merged hierarchy bug (2026-10-15,
  user-reported: a 72-entry FBX came in unassembled)** — ufbx applies the
  load-time normalization (target_axes rotation + target_unit_meters scale) to
  the ufbx ROOT node's transform, but both FBX walks (the archive parser and
  the retired flat loader before it) started from the root's CHILDREN — so a
  cm-authored file whose node scales carry the x100 cm→m compensation rendered
  x100 too large: the camera sat inside the giant mesh and every render came
  back near-black (the spider test asset had silently rendered empty since
  10-14; only hash-level checks passed, never pixel content). Fix: the FBX
  archive parser now captures the ufbx root's transform as
  `GeoArchiveResult::rootMatrix`, and `GeoArchiveRuntime::ensureFrameState`
  folds it into every root-level entry's evaluated local before anything
  downstream composes (SceneGraph emission chains, entry world matrices, the
  bake post-pass, ReadGeo's merged baking) — spider.fbx now renders the
  assembled ~0.7 m spider identically through ReadGeo merged, ReadGeoArchive
  chain and ReadGeoArchive baked (file-hash-equal renders). glTF is unaffected
  (no root normalization). The per-node FBX diagnostics under
  `NATRON_DEBUG_GEOIO` now also dump each walked node's evaluated local
  (t + diag) and the root transform, which is what exposed this.
- **ReadGeoArchive: Bake Transforms + panel space (2026-10-15, user request)** —
  **Bake Transforms** (File page, default off) bakes every mesh entry's
  evaluated world transform into its vertices; baked entries emit in world
  space attached to the archive root (identity entry world matrices), so the
  initial load shows the object as authored independent of the node chain.
  Implemented as a `bakeMeshWorld` flag on the shared GeoArchiveRuntime: the
  per-frame post-pass bakes payloads with the chain composed from the frame's
  own node locals (identity worlds keep the input payload — no copy for
  already-world-space skinned glTF), `getMeshDataAt` serves the baked frame
  state for rigid meshes too when on, and the knob toggles the flag + clears
  the frame cache (no re-parse). The archive tree widget got real room:
  minimum height 360 (was 180), vertical expanding policy, name column
  stretched; and the Info labels (both archive and ReadGeo) are now
  multi-line so the one-line stats string stops stretching the panel.
  Verified headlessly through Cycles: bake-on/off/ReadGeo-merged spider
  renders hash-equal, baked BoxAnimated still animates (f1 != f40), the
  full format battery renders real content for all five test assets.
- **ArchiveTreeWidget: checkable entry tree for every archive node
  (2026-10-15)** — the ReadAlembicArchive-only settings-panel tree is
  generalized into `Gui/ArchiveTreeWidget.{h,cpp}`: it now takes any
  EffectInstance implementing the `ArchiveProvider` interface, reads
  `getEntryTree()` through the interface, writes the node's hidden
  `excludedPaths` knob per checkbox (the filter machinery both archive
  nodes already shared) and connects to the `archiveReloaded()` signal
  by name (both ReadAlembicArchive and ReadGeoArchive declare it), so the
  connection is class-agnostic. **ReadGeoArchive's settings panel now has
  the same checkable hierarchy view as ReadAlembicArchive** — every
  node/mesh entry listed with type/vertex columns, searchable, check/
  uncheck all, branch check/uncheck, driving the live filter. Verified
  headlessly by driving `excludedPaths` directly (the same knob the widget
  writes): excluding "/node" on BoxAnimated.glb drops the visible entry
  count and empties the render; clearing it restores the scene; the
  refactored shared-runtime archive node still animates (f1 != f40).
  GUI pass of the widget itself pending (it is the same widget logic
  ReadAlembicArchive has been using).

- **ReadGeo universal — glTF/FBX animation, Freeze at Frame, Bake Transforms
  (2026-10-15)** — ReadGeo and ReadGeoArchive now share one parse + evaluation
  engine (`GeoArchiveRuntime` in ReadGeoImport.{h,cpp}: the parsed archive, the
  live ufbx scene, the lazily-filled per-frame cache and the matrix time-mapping
  helpers); the flat stage-1 loaders (ReadGeoGltf.cpp / ReadGeoFbx.cpp, the
  GeoImportResult contract) are deleted. ReadGeo's glTF/FBX merged mode
  **animates**: each visited frame re-bakes every part's evaluated world matrix
  into the concatenated vertex array (cache keyed by source frame + Object
  selection + Bake Transforms, so an unvisited frame is the only build cost).
  Rigid single-part selection animates through `MeshData::transform` (sub-frame
  matrix lerp, so motion blur samples smoothly); skinned parts deform per frame.
  New File-page knobs: **Freeze at Frame** (+ Freeze Frame) pins the evaluation
  to a fixed frame — the "show static frame X" snapshot, also honored by the
  `.abc` sample path — and **Bake Transforms** (single-part: the part's world
  matrix goes into the vertices instead of the transform slot, reproducing the
  old always-baked behaviour). Frame-varying metadata follows the freeze state
  (frozen = static = cache-friendly). ReadGeoArchive behaviour is unchanged by
  the refactor; its glTF loader gained the embedded-texture extraction (data
  URI / buffer view → content-hashed temp file) ported from the retired flat
  loader, so embedded GLB textures reach the archive node too. Verified
  headlessly through Cycles (assets in `tools/geoio-tests/`): BoxAnimated merged
  rotates (f1 vs f40 pixel content differs), frozen f1 == f40 (byte-identical
  except the EXR frame-stamp header field), bake-on/off renders hash-equal,
  RiggedFigure walk cycle animates (distinct deformed states per frame), the
  19-piece FBX spider renders as one assembled merged mesh, Avocado keeps its
  embedded texture. The `NATRON_DEBUG_GEOIO` dump now reports the built
  merged/single geometry (frame, selection, bake flag).
- **3D viewport gizmo: Shift increment snapping + rounded write-back (2026-10-21)** — user
  request. Holding Shift while dragging the translate / rotate / scale gizmo snaps in steps set
  on Preferences > 3D Viewport > Gizmo (`Snap translate` 0.5 units, `Snap rotate` 15 deg,
  `Snap scale` 0.1; 0 = off). ImGuizmo's `snap` argument quantises the cumulative delta since
  the drag started (Blender-style increments, not an absolute grid). Separately the values the
  gizmo wrote were raw float-decompose noise (`scale 0.999997`, `translate -13.66400`): the
  write-back now rounds translate / scale to 1e-4 and rotate to 1e-3 deg, in DOUBLE (a float-
  rounded 1.0815 is 1.08150005... as a double and the SpinBox, which shows 2 decimals or else the
  full 16-digit form, printed `1.081500`; first GUI pass caught this). Safe because ImGuizmo
  translates / scales from the drag-start values and the matrix is rebuilt from the knobs each
  paint; rotation is a per-paint delta so the error is bounded by half a step. Needs a GUI check.
- **3D viewport: orbit snapped the view onto the selected node (2026-10-21)** — user report:
  tumbling "seemed to snap the rotation point to a different location". Cause: Preferences >
  3D Viewport > "Orbit around selection" (default on) re-aimed `camTarget` at the selected
  node at every Alt+LMB press, keeping the eye, so the view swung onto the selection before the
  orbit started; and the node-graph selection is synced into the viewport every paint, so
  merely having a Card3D selected while editing its knobs triggered it on every tumble. Fix
  (`Gui/Viewport3D.cpp`): the press captures the node's drawn position (worldMatrix x pivot,
  where the gizmo sits) as `orbitPivot` and the look-target's offset from it in the camera
  frame; the drag then rebuilds `camTarget = pivot + offset(right, up, forward)` from the new
  angles, so eye and target rotate rigidly about the selection and the framing at press is
  preserved (Maya's tumble-about-selection). Over-the-pole up-hint flips mirror the stored
  right/up components. Needs a GUI check (TODO).
- **LensDefocus stack merged (2026-10-23/24)** — another agent's work, merged by three fast-forwards
  (RB-2.6 62d278bbb, b84b6d484, f13f6b4f8; Cycles fork feature/cycles-deep 3a20cc0b1). Per-commit
  details, probes, the regression testbed and the known limitations live OUTSIDE the repo in
  `complex_tools/zdefocus/HANDOFF.md`, `MERGE.md`, `MERGE_2.md` (the local tree only). In short:
  **LensDefocus** (`Engine/Dev/PostFX/LensDefocus.cpp` + `DefocusCore` + `LensTrace`) replaces the
  never-registered ZDefocus: physically based depth of field from image + depth, Position / Normal
  passes, tilt-shift focus plane, viewer focus picking, real lens designs ray traced through their
  glass (lens file or built-ins), lens image stages, **Use Deep Data** (deep Source defocused per
  sample) and **Device = GPU** (wgpu scatter, `DefocusGpu.cpp`, compiled with NATRON_FASTVOLUME).
  **DeepDefocus** is now LensDefocus with a deep input. **CyclesRender**: traced-lens camera
  (Lens / Lens File / Lens Colour), Focus From Camera, **Deep Layers** (hidden layers via
  `Film::deep_peel`), per-sample deep colour, kernel-side deep merge threshold (Deep Max Samples
  default 32 -> 8), **Device** CPU / GPU (CUDA) with CPU fallback (also on CyclesRenderSettings and
  RenderPass; render nodes show a connected settings node's values). **Camera3D** Focus Distance +
  ReadAlembicCamera F-Stop / Focus Distance. **Node graph L** lays out the whole graph with nothing
  selected. **Viewer** warning / error banners restyled (amber / red, readable). Windows packaging:
  optional `WITH_CUDA=1` (BUILDING.md step 10, tools/win-build/README.md); the default build stays
  CPU-only. Fixes on the way: DeepFromImage / DeepFromFrames row order, CyclesRender Preview Mode deep
  output misaligned, Petzval alpha bands. All headless checks passed on the merged builds; the deep and
  GPU parts still need the user's GUI pass (TODO.md).
- **ScanlineRender: ParticleInstance inside a Scene3D rendered nothing (2026-10-21)** — user
  report (Scatter3D → ParticleInstance → Scene3D → ScanlineRender black, Cycles fine). The
  Scene3D loop adopted the instancer but never fetched its particle data, and since the
  thread-safety pass (b8658d4c0) the draw pass builds instances from that private snapshot
  (`getInstancesFromData(motionBlurPData)`) instead of pulling the provider itself, so the
  list came back empty; the direct ParticleInstance → ScanlineRender wiring set it and worked.
  Now the scene path fetches the data when it adopts the instancer, and a directly wired
  instancer is no longer also handed to `extractGeometries`. GUI-script probe: the Scene3D
  path now covers the same pixels as the Cycles render of the same scene (alpha mean 0.1186
  vs 0.1189). Noted while probing, NOT fixed: three ScanlineRender writes rendering at the
  same time made one of them fail at the multisample FBO allocation (`glCheckFramebufferStatus`
  incomplete); sequential renders are fine.
- **Colour picker: HSV page dead on Qt6 + 0..1 ceiling (2026-10-20)** — user report: the
  RGB / HSV switch in the colour selector did nothing. `QButtonGroup::buttonClicked(int)` was
  removed in Qt6 (renamed `idClicked`), so the string-based connect in ColorSelectorWidget failed
  at runtime and the page stack never switched; now connected through `buttonClicked(QAbstractButton*)`,
  which exists in both Qt versions. Same widget: R/G/B and V spinboxes capped at 1.0 (a Natron 2.5
  limitation the report also raised), which also clamped an HDR knob value the moment the dialog
  opened. The ceiling is gone on those four; H, S, A stay 0..1, the sliders clamp their own
  position and every QColor the widget builds (triangle, hex, slider tints) clamps first since
  QColor rejects components outside 0..1.
- **Crop "Reformat" sets the output format for every Extent (2026-10-20)** — user report: ticking
  Reformat on a Crop only moved the crop to (0,0) without changing the stream's format. Upstream
  openfx-misc only sets the format for the Format / Project extents (its hint even says to add a
  Reformat node). Patched in `tools/win-build/patches/openfx-misc.patch` (shared by the Linux
  build): `CropPlugin::getClipPreferences` now also handles Size (the crop rectangle at the
  timeline's current frame, since a format can't be animated) and Default (the input region).
  Headless-verified: format follows the rectangle and its edits, RoD lands at the origin. Needs
  a rebuilt Misc.ofx; the dev install got one, releases pick it up from the patch.
- **TransformGeo renamed Transform3D (2026-10-20)** — plugin id `fr.inria.built-in.Transform3D`,
  class `Transform3D` (still a `Group3D` subclass in Group3D.h), label Transform3D; the Nuke node it
  mirrors is still called TransformGeo in the descriptions. The node never shipped in a release, so
  no alias for the old id: a dev-build project saved with a TransformGeo node needs that node
  re-created.
- **Cameras and lights follow Group3D / Transform3D everywhere (2026-10-19)** — the user asked
  for lights and for a grouped projector camera. Audit: Cycles and FastVolumeRender already placed
  lights from the SceneGraph world matrix (so grouped lights worked there), but ScanlineRender took
  the light's own knobs and never looked inside a group for a light, Cycles' dome rotation read the
  knobs, and every camera consumer (ScanlineRender, Cycles, Project3D, UVProject, GeoBuilder, the
  viewport look-through) went through `CameraProvider::getCameraPosition`, which was the knobs +
  Motion layers only. New `Group3D::getParentWorldMatrix(child)` finds the group a node is wired
  into by walking its OUTPUTS (through Dots; the axis input does not count) and composes that
  group's `getLocalMatrix` with its own parents. `Camera3DNode::getCameraPosition` now returns the
  WORLD pose (local × parent, Euler via `RotationConventions::decompose`); the SceneGraph builds the
  camera's local matrix from the new `getLocalCameraPosition` and parents it itself, so nothing is
  applied twice. `Light3D::getWorldPosition` does the same for lights; ScanlineRender uses it and
  finds lights nested in groups (`findLightInGroup`); the Cycles dome mapping takes its rotation
  from the SceneGraph world matrix. Net: a Camera3D under a Transform3D renders, projects
  (Project3D) and look-throughs from the grouped position; a Light3D under one lights from it in
  all three renderers. Not covered: ReadAlembicCamera / CameraTracker cameras under a group (their
  providers do not consult the parent), and look-through orbit/pan of a grouped camera writes the
  knobs as if ungrouped. A node wired into two groups takes the first one found.
- **3D viewport: Group3D / Transform3D draw their real bounds (2026-10-19)** — the group marker
  was a fixed 4-unit dashed cube at the node origin that read as a bounding box but never followed
  the children (the user noticed it after Move Pivot to Centroid). Now `drawGroupBounds()` draws,
  in world space before the matrix push, the union of every descendant's bounds (mesh vertices
  scanned once per `MeshData::version` into `meshBoundsCache`; primitives through GeoExtract; nested
  groups by `childIndices` recursion; lights / cameras / point clouds add nothing) as the dashed
  orange box, plus a cross at the pivot (`worldMatrix × pivot`, where the gizmo sits). The node
  origin keeps a small RGB tripod with a dashed diamond so a far-away group can still be found and
  clicked. Picking (`selectObjectAtPosition`) now tests `worldMatrix × pivot` instead of the node's
  own translate knobs, so parented children and pivoted nodes are clicked where they are drawn.
- **Transform3D / Group3D: Move Pivot to Centroid + Move Centroid to Origin (2026-10-19)** — the
  user asked for Houdini's Pre-Transform buttons. `Group3D::getChildrenBounds()` walks the children
  (nested groups under their own `getLocalMatrix`, everything else through `extractTriangleMesh`,
  so ReadGeo / primitives / GeoBuilder / Alembic archives all count; lights and cameras add nothing)
  and unions each child's transformed bbox corners in the node's pre-transform space at the
  current frame. The buttons (one row, Transform page) set Pivot X/Y/Z to the box centre, or
  Pivot + Translate = −centre (Enable Transform switched on) so the geometry's centre lands on the
  origin and later Rotate / Scale turn around it there. Folded into the main knobs rather than a
  separate pre-transform block so the gizmo and the panel stay in agreement. No geometry below →
  a persistent warning, knobs untouched.
- **3D hierarchy composed in the wrong order — fixed (2026-10-19)** — found while making the
  gizmo parent-aware for Transform3D. `SceneGraph::multiply(a, b)` applies `a` first, then `b`
  (on GL-layout arrays it is B × A), but pass 3 called `multiply(parent.world, local)` and the
  Alembic entry chain `multiply(parentW, lm)`: children of a rotated / scaled parent were moved by
  the parent first and then by their own offset, so a child at x=2 under a parent rotated 90°
  stayed at x=2 and turned in place instead of swinging to z=−2. Proven with a Blender-exported
  2-level Alembic (Root rotZ 90 › Child cube at local (2,0,0), Blender world (0,2,0) → Y-up
  (0,0,−2)): the old build rendered it at x=+2, pixel-identical to the reversed candidate.
  ReadAlembicArchive's own `getEntryWorldMatrix` (ScanlineRender + motion blur) always composed
  Parent × Local correctly, so Cycles / the 3D viewport disagreed with ScanlineRender on any
  archive with a non-trivial parent. Fixed in pass 3, the entry chain, and Group3D's axis
  composition (`multiply(trs, axis)`); `multiply` is now documented in SceneGraph.h. Behaviour
  change for existing projects only where a Group3D transform or an archive parent carried
  rotation / non-uniform scale (translation-only parents commute). Pass 4 (archive user transform
  applied outermost in world space) is unchanged and still correct.
- **ScanlineRender renders Group3D / Transform3D children (2026-10-19)** — `extractGeometries`
  never recursed into a group: geometry under a Group3D / Transform3D wired into ScanlineRender's
  scene simply vanished. It now extracts every child input and parents each GeoData under
  `Group3D::getLocalMatrix()` (axis × T·R·S around the pivot), so SLR matches the viewport and
  Cycles. Lights / volumes / particle systems are still only picked up at the Scene3D level.
- **3D viewport gizmo is parent-aware (2026-10-19)** — the handle used to be drawn from the
  node's own knobs alone, so a child of a Group3D (transform on) or a Transform3D with an axis
  input showed its gizmo at the un-parented position. The gizmo now seeds with Parent × Local
  (group chain world matrix, plus the node's own axis matrix for a Group3D / Transform3D) and
  on drag converts back with Parent⁻¹ (new `invertMatrix4`) before writing the knobs. Archives
  are exempt (their user transform is world-space by design). Caveat: a non-uniformly scaled
  parent makes the decomposed child rotation approximate (ImGuizmo's polar-free decompose).
- **Transform3D node + Group3D axis input / Pivot / Uniform Scale (2026-10-19)** — the user asked
  for Nuke's TransformGeo. Group3D already applied one T/R/S to its children, so it grew the missing
  pieces instead of a new code path: an **axis** input (index `getNumChildInputs()`, after the
  children) whose node becomes the parent transform — any 3D node's translate/rotate/scale(+uniform)
  knobs read by name, or another Group3D / Transform3D's full matrix so chains nest — plus
  **Pivot X/Y/Z** (via the existing `SceneGraph::buildTRSPivot`, `SceneNode::pivot` seeds the gizmo
  on it) and **Uniform Scale**. `Group3D::getLocalMatrix()` = axis × T·T(P)·R·S·T(−P) and SceneGraph
  pass 1 takes that matrix directly. **Transform3D** is a subclass in Group3D.h: one `geo` child
  input + `axis`, Enable Transform on by default, own plugin ID / menu entry under 3D. Every place
  that walked a group's inputs with `getNInputs()` / `GROUP3D_MAX_INPUTS` (SceneGraph pass 2,
  CyclesPassRender::collectSceneNodes, CyclesRender object lookup + focus list, CyclesRenderPass
  non-Cycles walk, FastVolumeRender particle lights) now uses `getNumChildInputs()` so the axis node
  is never treated as a grouped object. Old projects: new knobs default to the identity; the
  Group3D page is now titled "Transform" (knob names unchanged). Not done: look-at input; the
  gizmo still ignores a parent (axis or group) transform, as it always did for grouped children.
- **Linux: no more startup abort on Wayland sessions (2026-10-19)** — GitHub issue #5: on Ubuntu
  26.04 / GNOME Wayland the AppImage died with "Error while creating OpenGL context: EGL: Wayland
  contexts are not supported and need to be enabled at build time". The AppImage is built without
  native Wayland GL on purpose (Rocky 8 EGL headers, xcb-only Qt, runs through XWayland), but the
  upstream switch in `AppManagerPrivate` picked the EGL path from `WAYLAND_DISPLAY` alone, which
  every Wayland desktop sets, and hit the compiled-out stub. New `useWaylandGLContext()`: a build
  without `__NATRON_WAYLAND__` always uses GLX; otherwise `NATRON_DISABLE_WAYLAND` forces GLX,
  `QT_QPA_PLATFORM` decides when set (first entry `wayland*` → EGL, `xcb` → GLX), and only then
  `WAYLAND_DISPLAY` counts. Workaround on older AppImages: `NATRON_DISABLE_WAYLAND=1`. README /
  BUILDING updated.
- **3D viewport: GPU-cached meshes (2026-10-15)** - orbiting a 1.5M+ triangle scan was sluggish
  because `Viewport3D::drawMeshNode` re-sent every triangle in immediate mode on every paint (CPU
  headlight per face + ~10 GL calls per triangle, then the edge list again for the wire pass).
  New `Gui/Viewport3DMeshCache`: each MeshData is uploaded once as a flat corner array (position,
  face normal as GL_BYTE, uv; 24 B/corner) + the original vertices and polygon edge list as an
  index buffer, drawn with one glDrawArrays / glDrawElements through a small compat-profile
  shader that reproduces the old headlight (ambient 0.15 + abs(N.L)) and texture modulate.
  Keyed by MeshData address (weak_ptr guarded) + new `MeshData::version`, bumped by
  `bumpMeshVersion()` in ReadGeo / ReadAlembicArchive per-frame vertex updates and
  `reverseMeshWinding`. 1.5 GB budget with least-recently-painted eviction; context recreation
  forgets the names (initializeGL). Still on the immediate-mode path: UVProject / Project3D /
  MergeMat projections (per-paint texcoords), Face Orientation mode, meshes over budget.
  Measured with a GUI probe (scratch vp_probe.py, grabFramebuffer timing) on a 925K-triangle OBJ:
  86.8 ms/paint (installed build) -> 18.6 ms/paint (new), identical frame. Next: fast navigate
  while dragging, projection layers on the buffer path, ParticleInstance prototypes via the cache.
- **Scatter / instancing: Scatter3D + mesh prototypes in ParticleInstance (2026-10-14)** — the
  user's "scatter points on a ground, instance Megascans debris, foliage on a hilltop" ask. Before:
  ParticleInstance prototypes were hard-coded to Cube3D / Sphere3D in both renderers, with a fixed
  orange shader, and nothing could sample a mesh surface. Now: (1) `Engine/Dev/Scene3D/GeoExtract`
  flattens any renderable geo (primitives via their generators with winding fixed to the analytic
  normals, MeshProvider meshes fan-triangulated with per-corner UVs, ReadAlembicArchive entries baked
  with their entry matrices) into a `TriMesh` with the node's own transform and its MaterialProvider;
  (2) `ParticleInstance::getPrototypeMesh` wraps it, `GeoInstance::m` is the full instance matrix
  (T x base rotation x per-ID random rotation x scale), base rotation = velocity (as before) else
  Align to Normal (Rodrigues from Up Axis onto the particle normal), new knobs Align to Normal, Up
  Axis, Random Rotation x/y/z, Random Scale min/max, Seed, Apply Prototype Transform; (3) CyclesRender
  builds one shared `ccl::Mesh` per prototype (UVs, normals) with `createMaterialShader` on the
  prototype's material (so a Megascans ReadGeo + Material3D instances with its textures), `tfm =
  inst.m x protoLocal`, motion blur as before; ScanlineRender extracts prototypes the same way,
  `buildFlatGeo` takes per-corner UVs, the instance shader gained `u_tex` with the Material3D
  diffuse preview texture; the 3D viewport draws the real prototype meshes (face-lit, textured via
  the preview texture cache) under a 1.5M-triangle budget and the prototype's real bounding box
  above it; (4) `Particle` gained `nx, ny, nz` (zero = no normal); (5) new **Scatter3D** node
  (Particles group): surface geo in, optional density mask through the surface UVs, area-weighted
  triangle CDF + uniform barycentric sampling, Slope Limit / Min Distance (hash grid) / density
  rejection, Normal mode, static particles with the face normal, cached per (hash, time). Headless:
  Card3D ground + Scatter3D + ParticleInstance (red Cube3D by its own knobs, green Sphere3D through a
  Material3D) rendered in Cycles; see the test notes in TODO. Not done: subdivision / true
  displacement on instanced prototypes (the shader-level bump path works), per-instance material
  variation, GPU hardware instancing in ScanlineRender (still one draw per instance).
  First GUI pass (same day): vertical surfaces at the default Slope Limit 90 lost every sample to
  the cos(90) = 6e-17 float edge (tolerance added); Size min/max clamped at 0; the 3D viewport's
  bare-particle point sprites used a fixed 500 px-per-unit constant and did not match the
  instancer or the renders, now sized from the active projection ([1][1] of the projection matrix
  x half the GL viewport height, so the orbit camera and a looked-through Camera3D both match,
  512 px cap; Volume3D/ReadVDB splat previews keep the old scale); Scatter3D gained a
  viewport-only **Display Size** multiplier (read by Viewport3D by knob name `displaySize`,
  no evaluate-on-change, repaint via knobChanged).
- **PatchFill Detail tab: texture-bombed clone stamps (2026-10-13)** — the user's follow-up: the
  lattice ramp is only ever smooth, so bring texture back the way texture bombing does. Third
  input **Detail**, Detail page: Amount, Source (Band ring / Region rect / Detail input at the
  hole's position), Stamp Size, Stamp Density, Rotation / Scale Variation, Flip, Detail Frequency,
  Stamp Filter (Bilinear / Nearest), Seed; Output mode **Detail** shows the layer over mid grey.
  Implementation (`buildDetailLayer`): a `Plane` of the clone source with per-pixel validity (the
  grown shape and the feathered matte are never cloned), a validity-normalised separable box blur
  gives the low-pass, stamps copy `src - lowpass` through a rigid transform (flip, rotate, 1/scale)
  with a flat-core / soft-rim disc kernel composited "over" (later stamps win, so overlaps don't
  average the texture away), then a coverage pass walks the fill pixels in random order and stamps
  wherever coverage < 0.6, because random scatter leaves Poisson gaps and band stamps whose source
  touched the hole drop pixels. Band centres sit 1.1-3 stamp widths outside the grown shape. Log
  Space applies to the stamps too. Lessons: the first kernel `(1-r^2)^2` left only each stamp's core
  visible (sparse 10 px blobs at 32 px stamps, half the texture energy); bilinear resampling of
  per-pixel noise costs ~1/3 of its energy by construction, hence the Nearest option. Headless
  (static Noise plate over the ramp, 50-stop light, disc mask): high-pass energy inside the fill vs
  the surrounding ring = 0.0001 with Detail off, 0.054 Bilinear, 0.0835 Nearest, 0.0848 Detail
  input, against 0.0846 outside; the smooth-fill regression test is unchanged (0.005).
- **ContentFill node: PatchMatch content-aware fill (2026-10-14)** — the tier above PatchFill the
  user asked for: "a grid that samples outside the roto to replace what's within, pretty much a
  content aware, does that need AI?" No: `Engine/Dev/PostFX/ContentFill.{h,cpp}`, Filter group,
  inputs Source / Mask / Sample (both masks via `isInputMask`). Classical PatchMatch completion:
  work window = hole bbox + Search Radius; chamfer matte as in PatchFill; `Level` pyramid
  (`downsample`: 2x2 means that ignore hole pixels, hole = any, allowed = all); `diffuseInit` at
  the coarsest level; per level `buildTargets` (hole dilated by the patch radius), `initNNF` (from
  the coarser field x2 + parity, else random allowed centre), `nnfIterate` (alternating-scan
  propagation + exponential random search, `patchDist` = mean SSD with the target side on the
  current estimate and the source side on known pixels only, early-out past the current best),
  `vote` (every target patch votes its source pixels into the hole pixels it covers, weight
  exp(-d / mean d)), `upsampleInto` (bilinear). Allowed centres exclude the hole, the window margin
  and anything outside the Sample mask. Headless (contentfill_test.py): ramp rebuilt to 0.0000
  (iso-lines of a linear ramp are exact patch matches), vertical stripes 0.00025, noise plate
  100% texture energy, no mask = pass-through; ~7 px patches, 4 search passes, 3 refinements,
  auto levels. Single-threaded search for now (the vote and compose are the easy OpenMP targets if
  it gets slow on big holes). Not done: a direction bias; sample-region visualisation.
- **PatchFill Fill Method: Stretch (2026-10-14)** — the user's sketch for a bridge pillar in front of a
  building: grids either side of the shape whose rows line up, i.e. carry the surroundings straight
  across. New **Fill Method** (Lattice / Stretch), **Stretch Direction** (deg) and **Stretch Blend**.
  Per fill pixel, two rays along +-direction march (in work-region space, 1 px steps) until
  `dist > grow && alpha == 0`, average the first Sample Band clean source pixels (log space when
  Log Space is on), and the fill is `lerp(left, right, smoothstep(0.5 - blend/2, 0.5 + blend/2,
  tLeft / (tLeft + tRight)))`; one side only when the other ray leaves the work region; neither =
  the lattice ramp (so the lattice is always solved first). Detail stamps still layer on top.
  OpenMP over rows. Headless (vertical stripes + ramp, 120 px disc): Stretch at 90 deg reproduces
  the plate to 0.004 mean error, the lattice ramp 0.125, Stretch at 0 deg (wrong direction) 0.123;
  on the plain ramp Stretch 0.004 vs lattice 0.001; smooth-fill regression unchanged. This is Nuke
  Inpaint's Stretch Amount / Direction, done as a full method rather than a bias. Next tier if wanted:
  a PatchMatch content-aware fill with a sampling-region mask (the user's grids), classical, no AI.
- **PatchFill: stamp and matte edge breakup (2026-10-13)** — the user's first GUI test (a city plate,
  ~150 px stamps) showed the stamps as discs with visible rims and the Roto rectangle as a hard
  patch boundary. Each stamp now has its own two-octave value noise (`fbm2`, hash-seeded from the
  stamp RNG) that warps the outline: `r += (n - 0.5) * 0.8 * Edge Breakup` before the flat-core /
  soft-rim kernel, whose rim width is **Edge Softness** (was fixed at 0.55 of the radius); the
  stamp's bounding box grows by `1 + 0.4 * breakup` to hold the warped outline. **Opacity Variation**
  scales each stamp's weight by a random 1 - [0, v]. **Matte Breakup** / **Matte Breakup Scale** on
  the Controls page add world-space noise to the chamfer distance inside the feather band only
  (`dEff = max(grow + eps, d + (n - 0.5) * 2 * breakup * feather)`), so the fill boundary wanders
  but never retreats inside the grown shape (a light can't leak back). Checkerboard-plate detail
  views: breakup 0 = discs, breakup 1 = torn patches; matte view = disc with a ragged feather. The
  noise-plate numbers are unchanged (Nearest 0.0836 vs 0.0846 outside) and the smooth-fill
  regression still measures 0.005.
- **Zap3D endpoint handles drawn in the wrong space (2026-10-13)** — user report with a screenshot:
  the Start / End points and their line floated away from the bolt. `Viewport3D` called
  `drawZapEndpoints` inside the mesh node's `glPushMatrix` / `glMultMatrixf(sn.worldMatrix)` block,
  so the world-space endpoints were shifted by the node's translate (which, for Zap3D, IS the selected
  endpoint). The mesh and the pick code were right; only the drawing was off. Now drawn before the
  push, like the camera motion trail.
- **PatchFill node (2026-10-13)** — paint-out by lattice fill, the user's idea for killing lights in
  an HDRI without a clone/blur/merge stack. `Engine/Dev/PostFX/PatchFill.{h,cpp}`, Filter group,
  inputs Source + Mask (`isInputMask` so Natron adds the mask-channel selector; a Roto node is the
  usual source). Render (whole image, `supportsTiles` false): find the bbox of mask >= 0.5, chamfer
  3-4 distance transform over that bbox padded by Grow + Band + Feather, blend matte = max(soft mask,
  1 inside the grown shape, smoothstep feather outside), band samples = pixels with grow < d <= grow +
  band weighted by (1 - mask). The samples are binned into a Rows x Columns lattice over the grown
  bbox (known cells = band averages), unknown cells are solved by over-relaxed Gauss-Seidel with a
  cascade of half-resolution lattices as the starting guess (so 64x64 converges in a few passes),
  and the fill is a bilinear read of the lattice blended in through the matte. Optional signed-log
  interpolation (`log1p` / `expm1`) for HDR rims. Output modes Result / Fill (lattice everywhere,
  to inspect) / Matte. Knobs in pixels scale with the render scale. Verified headless
  (scratch patchfill_test.py: Ramp + 50-stop Radial light, 120 px disc mask): the light vanishes
  and the fill matches the ramp to 0.006 at 8x8 cells, 0.001 at 64x64; no-mask passes the source
  through unchanged. Not cloned texture: a Clone Offset is the obvious follow-up if wanted.
- **Node graph: many-input nodes readable (2026-10-13)** — Material3D's seven input arrows fanned
  out of a 100 px box with their labels piled on top of each other. `NodeGui::getManyInputsScale()`
  (+25% per non-mask input beyond four, capped at 1.75; inspectors excluded) now widens the node box
  and lengthens its disconnected arrows (2026-10-20: 1.5x at the cap, down from 2.5x — the taller
  comb was distracting on Group3D / Material3D). On such nodes each arrow starts from its own
  slot along the top edge (`Edge::setFanSlot`, index 0 rightmost) with an 18-degree lean per step
  instead of all radiating from the centre, labels are centred on their arrow and alternate between
  45% and 90% along it, so the seven read as a two-row comb. New hover aid: moving over one input arrow (or its label) fades the
  node's other input arrows and labels to 30% / 25% and draws the hovered one in light blue
  (`Edge::setDimmed` / `setHoverHighlight`, driven from `NodeGraph::refreshInputHoverDim()` in the
  idle mouse-move state, cleared on press and on leaving the view; tracked as node + input index,
  never a raw Edge*, since `initializeInputs` recreates edges). Preferences > Node Graph > "Dim
  sibling inputs on hover" (default on) disables it. Verified with a GUI script that grabs the
  graph viewport and synthesises mouse moves (scratch nodegraph_probe.py).

- **Material3D true displacement in Cycles (2026-10-13)** — the Displacement Map was always wired
  as `DISPLACE_BUMP`, so a height map only shaded and never moved anything. New **Displacement
  Method** knob (Bump / Displacement / Displacement + Bump, default Bump so existing projects
  render unchanged) is threaded through `MaterialProvider::getMaterialDisplacementMethod()` to
  `Shader::set_displacement_method()`. With Displacement, Cycles evaluates the displacement
  shader per vertex before the BVH build, moves the mesh's existing vertices and rebuilds the
  vertex normals, so scans (Megascans LOD0) get real silhouettes and self-shadowing. There is
  still no subdivision — the mesh sync emits plain triangles — so a Card3D or low-poly primitive
  barely changes; adaptive subdivision (`Mesh::add_subd_face` + dicing camera, OpenSubdiv is
  already compiled in on both platforms) landed the same day, see the next entry. The 3D viewport and ScanlineRender
  deliberately stay on bump/normal maps. No scene-hash work needed: CyclesRender already folds
  the material node's own `getHash()` in. Same day: Material3D gained a seventh image input,
  **Displacement**, so the height map can be graded in the comp before it displaces (a connected
  input overrides the file knob). It bakes to a half-float EXR via the shapes' `bakeImageInputToExr`
  rather than the colour maps' RGBE `.hdr`, whose 8-bit mantissa would stair-step the surface;
  `getMaterialInputsHash` now spans `getNInputs()` so the bake and scene hash notice the new slot.
- **Render-time adaptive subdivision in Cycles (2026-10-13)** — the second half of displacement.
  Every mesh node (Card3D, Sphere3D, Cube3D, Cylinder3D, ReadGeo, ReadAlembicArchive, GeoBuilder)
  gained a **Subdivision (Cycles)** group — Subdivide / Type (Linear, Catmull-Clark) / Dicing Rate
  (px) / Max Level — through a new `SubdivisionProvider` interface
  (`Engine/Dev/Scene3D/SubdivisionProvider.h`, header-only: shared knob factory + reader). With
  Subdivide on, `CyclesRenderer` hands the node's polygons to Cycles as subdivision faces
  (`buildSubdivisionMesh`: ReadGeo/Alembic keep their quads and n-gons; primitive triangles are
  passed through, a 4-vertex card is rebuilt as one quad) with UVs in `subd_attributes`, and Cycles
  dices them adaptively against `scene->dicing_camera`, which is now configured alongside the
  render camera (same `configureCamera` lambda, plus Offscreen Dicing Scale). Deformation
  motion-blur positions move to `subd_attributes` on subdivided meshes. CyclesRender gained Dicing
  Scale / Preview Dicing Scale / Offscreen Dicing Scale (per-node rate x scale; preview renders use
  the coarse scale like Blender's viewport/render split; RenderPass previews use 8, finals 1);
  the scales are hashed. Headless-verified: an edge-on Card3D with a striped height map and true
  displacement is flat without Subdivide and corrugated with it (silhouette coverage 19.6k -> 30.7k
  px); Linear and Catmull-Clark both run on a Sphere3D; preview dicing renders. Render-only by
  design: the 3D viewport and ScanlineRender keep drawing the base mesh. Not yet exercised:
  deformation motion blur on a subdivided Alembic (code path moved, needs an animated asset).

- **OCIO preference wins over the `OCIO` environment variable (2026-10-12)** — a user with a
  system-wide `OCIO` variable (ACES 1.0.3) reported that nothing chosen in Preferences > Color
  Management ever took effect. Upstream `Settings::tryLoadOpenColorIOConfig()` read the variable
  first and only looked at the dropdown when it was empty, then wrote the same path back into the
  process environment, so the preference could never win. Now the dropdown decides: a new
  "Environment variable (OCIO)" entry uses the value captured at startup and is the default
  whenever the variable is set (upstream behaviour preserved, no startup-check nag for it); any
  other entry overrides the variable for Natron only, so Blender/Resolve keep theirs. Settings
  saved before the entry existed are switched to it once (hidden `ocioEnvEntryMigrated` flag) so
  nobody's config changes on upgrade; if the saved entry is Environment but the variable is gone,
  the bundled default loads with a log line. Bundled-config lookup factored into
  `findBundledOcioConfig()`. README / BUILDING updated.
- **Zap3D (2026-10-09)** — procedural lightning as 3D geometry, the sibling of the Nik Kit 2D
  Zap: the same midpoint-displacement bolt (branching, smooth Wiggle, Restrike, Flicker, Progress,
  tip taper, Bolt Variation) between Start/End knobs or the `from` / `to` inputs (any node with
  Translate knobs, or a Light3D), meshed as a thin tube. Implemented as MeshProvider +
  MaterialProvider so Scene3D / viewport / ScanlineRender / Cycles pick it up with no consumer
  changes; the Material page defaults to Emission Strength 50, so in Cycles it is a real light
  (verified headless: lit floor + cube shadow). FastVolumeRender got one block that turns each
  wired Zap3D into a chain of point lights along its channels (Lights page: Max Lights, Light
  Intensity, Light Range), flickering with the emission. Frame-varying metadata. Viewport and
  ScanlineRender show the tube grey / white (no emission there): add the 2D Zap or Glare in comp.
  Same day: draggable endpoints. Edit Point (Start / End) mirrors the chosen endpoint into
  translateX/Y/Z the way Path3D does, so the stock gizmo moves it; the viewport draws both points
  (selected one white, click to pick) and the node publishes its mesh pre-shifted by the mirror so
  the consumers' translate lands it back in world space. The Transform page is gone: Start / End
  (or the from / to inputs) are the placement. Also a **Camera Visible** toggle on the Material
  page: off clears PATH_RAY_CAMERA on the Cycles object, so the bolt lights the scene (shadows,
  reflections, volumes) without the tube showing in frame (verified headless: same lit floor, no tube).
- **nik-kit-natron bundled (2026-10-07)** — bespoke 2D tools now live in their own OpenFX plugin
  repo, https://github.com/Niik-l/nik-kit-natron (GPL-2.0+, CMake like openfx-misc, own
  Windows+Linux CI), so they also run in upstream Natron and other OFX hosts. The fork pins it
  (`NIK_KIT_REF` in config.sh) and builds/installs/verifies `NikKit.ofx` like the other plugin
  sets on both platforms; its `pyplugs/` land in `Plugins/PyPlugs/NikKit`. Menu group "Nik Kit".
  First node: SoftThreshold (soft-knee highlight isolation), the source stage of the planned
  physically-based Glare node (plan in the local NIK_KIT_PLAN.md).
- **SeExpr nodes on both platforms (2026-10-07)** — a user hit `Copy_N` failing with
  `'NoneType' object has no attribute 'setScriptName'`: the PyPlug creates
  `fr.inria.openfx.SeExprSimple`, which neither package had. SeExpr, SeExprSimple, SeNoise and
  SeGrain live in openfx-io and are built only when `FindSeExpr2` finds the SeExpr 2.11 library;
  35 of the 306 bundled community PyPlugs create one of them. Windows: MSYS2 package
  `mingw-w64-x86_64-seexpr` (headers flat in include/, exactly where FindSeExpr2 looks). Linux:
  SeExpr 2.11 built from source into /usr/local with upstream Natron's six SDK patches
  (`tools/jenkins/include/patches/SeExpr`). Upstream openfx-io bug fixed in our patch: its
  CMake read `${SEEXPR2_LIBRARIES}`/`${SEEXPR2_INCLUDES}` but the find module sets
  `SEEXPR2_LIBRARY`/`SEEXPR2_INCLUDE_DIR`, so the nodes compiled but never linked. New guard on
  both platforms: the verify step scans every bundled PyPlug for the plugin IDs it creates and
  fails if one is missing (only `OpenFX.Yo.ResolveMath`, third-party, is tolerated: 2 PyPlugs,
  broken upstream too). Plugin count 580 -> 584.
- **Linux: startup crash with NVIDIA drivers fixed (2026-10-05, issue #2, shipped in 2026.10.06)** —
  the 10.02 AppImage segfaulted in `QPlatformBackingStore::rhiFlush` at first paint on NVIDIA
  (Ubuntu 24.04, Mint 22.3; Qt shader compile with an empty log). Cause: Natron releases its
  own GLX contexts by binding None, and the GLX current context is per thread, so on the GUI
  thread this unbound Qt's compositor context (plugin GL detach on node create/destroy, the
  context pool's first-context probe). `OSGLContext_x11` now keeps a registry of Natron's
  contexts and a thread-local record of the foreign (Qt) context/drawable/display current when
  one of ours was bound, restored on release via `glXMakeContextCurrent`. `restoreGuiGeometry()`
  also called `showMaximized()` inside `setupUi()` (before the UI and GL widgets existed); the
  saved state is applied on the next event-loop turn. AppRun exports
  `__GL_THREADED_OPTIMIZATIONS=0` unless user-set. Confirmed by two NVIDIA users, including with
  threaded optimizations forced on. Also: Qt 6 `errorOccurred` in FileDownloader.
- **Windows package: Qt image-format plugins (2026-10-06)** — PySide6 scripts/PyPlugs using
  `QImage`/`QPixmap` could only write PNG (only `platforms/qwindows.dll` was shipped). `06-install`
  now copies `imageformats/` (JPEG, TIFF, WebP, SVG, GIF, ICO, ICNS, TGA, MNG, WBMP, JP2; packages
  qt6-imageformats + qt6-svg) and `07-verify` requires jpg/tiff/webp. Natron's own I/O (OIIO)
  was never affected; Linux already bundled the set.
- **Python `Effect.destroy()` crash class (2026-10-02)** — `destroy()` left a draggable ghost
  node (drag -> SIGSEGV in `NodeGraph::checkForHints`) because `Node::deactivate()` skips its GUI
  hide for a node being destroyed and `NodeGui::destroyGui()` never hid the item; the deleted
  settings panel also stayed in `Gui`'s open-panels list (crash when creating the next node).
  Fixed: destroyGui hides/removes the item, DockablePanel's dtor leaves the list, hint and undo
  guards. The Python API now raises `RuntimeError` for any call on a destroyed node
  (`Effect::liveNode()`/`UserParamHolder::holder()` throw; wrappers generated with
  `exception-handling="yes"` — a `PyErr_SetString` inside a wrapped C++ method is NOT propagated
  by this shiboken). `destroy()` completes on the next event-loop turn.
- **openfx-arena on Linux too (2026-10-02)** — the AppImage builds and ships `Arena.ofx`
  (Rocky/EPEL packages + libcdr 0.1.9 and ImageMagick 7.1.2 from source; the image's HarfBuzz
  rebuilt with GLib, without which Rocky's pango fails to load: `hb_glib_script_from_script`).
  The 9-distro matrix now renders an SVG through the bundled plugin, which is what caught that.
  README lists openfx-arena as bundled on both platforms.— Developer  behaviour under ACES — check in the GUI. Linux followed on 2026-10-02 (entry above).Reference

> **Status: live doc — updated alongside `RB-2.6` work.** Previous revisions are
> in git history (`git log -- DEV_3D_SYSTEM_CHANGELOG.md`).
>
> Companion docs:
> - [`NODE_REGISTRY.md`](NODE_REGISTRY.md) — registered-node list with one-line descriptions
> - [`Engine/Dev/WIKI.md`](Engine/Dev/WIKI.md) — user-facing knob/workflow reference
> - [`Engine/Dev/TODO.md`](Engine/Dev/TODO.md) — running completed/in-progress/blocked lists per subsystem
> - [`GIT_WORKFLOW.md`](GIT_WORKFLOW.md) — branch / commit conventions

## Overview

The 3D system adds a 3D viewport, Cycles renderer, GLSL/MRT scanline renderer,
material system, Alembic I/O, OpenVDB support, lighting, deep compositing, and
a particle simulation pipeline to Natron. All on the `RB-2.6` branch.

Recent milestones:

- **openfx-arena in the Windows package (2026-10-01)** — user feedback: no SVG import.
  ReadSVG lives in openfx-arena, which the fork had never built on either platform (the
  README had wrongly claimed it until 2026-09-21). `tools/win-build` now clones, patches,
  builds, installs and verifies `Arena.ofx` (19 plugins: ReadSVG/PSD/Krita/CDR/PDF, Text,
  ImageMagick filters). `patches/openfx-arena.patch`: C++20 (MSYS2 poppler 26.x headers use
  std::span / starts_with), quoted CMAKE_SYSTEM_PROCESSOR (same MSYS2 CMake quirk as
  misc/io), and three missing link inputs: pangoft2 (`pango_fc_font_map_set_config`),
  libpoppler core (`GlobalParams` in ReadPDF) and shlwapi (`PathRemoveFileSpecA`).
  Verified headless: ReadSVG -> Write renders a test SVG to PNG. Arena carries its own copy of
  OpenFX-IO's GenericReader/GenericOCIO (newer than our pinned openfx-io; our colorspace patch
  does not apply there), so its readers may still show the old `default`-colorspace
  behaviour under ACES — check in the GUI. Linux (ASWF image) still to do.
- **Preferences > 3D Viewport page (2026-09-21)** — from VIEWPORT3D_SETTINGS_PLAN.md.
  User doc + screenshot: [wiki: 3D Viewport preferences](https://github.com/Niik-l/Natron/wiki/3D-Viewport-Preferences)
  ([image](https://raw.githubusercontent.com/wiki/Niik-l/Natron/images/viewport3d-preferences.png)).
  New knob page in `Settings::initializeKnobsViewport3D()` (persists like every
  preference; nothing in the project format changes), pushed live through
  `AppManager::viewport3DSettingsChanged` -> `Viewport3D::onViewport3DSettingsChanged`
  (a repaint; the viewport reads the settings at paint / press time).
  **Navigation:** one `classifyNav(button, modifiers)` mapping now serves the free
  camera, the look-through Camera3D edit AND the right-click Blast-menu
  suppression (`rightPressWasNav`), replacing three drifting copies of the
  button checks. Presets: **Maya / Nuke** (default: Alt+LMB tumble, Alt+MMB
  track, Alt+RMB dolly), **Blender** (MMB orbit, Shift+MMB pan, Ctrl+MMB dolly —
  no Alt, for Linux WMs that grab Alt+drag), **Natron (legacy)** (the old mix).
  Plus orbit / pan / zoom speed multipliers (free camera; the look-through edit
  keeps its own gains), invert wheel, orbit-around-selection (now the node's
  WORLD position, was the local one) and clamp-vertical-orbit (off = tumble over
  the top; paintGL flips the LookAt up hint past the pole). Plain LMB drag always
  selects. **Background & grid:** Solid / Gradient background, colours, grid line
  colour — clear colour set every frame in paintGL (a one-off in initializeGL
  could not follow a change), gradient = clip-space quad with depth off before
  the scene; the ~59 other overlay colours are deliberately not themed.
  **Startup defaults:** field of view (applied to new viewports and Reset View),
  near / far clip floors (the adaptive scaling with camera distance stays), grid
  on at startup, default shading (indexed by `Viewport3D::ShadingMode`, whose
  order is Wireframe, Shaded, Shaded+Wire, Flat, Face Orientation). Headless
  builds untouched: getters live in Engine, only Gui reads them.
- **Formats: new nodes start on the project format; format names get no spaces
  (2026-09-21)** — audit of the July New/Edit/Delete Format work against Nuke
  (headless round trip on the 09.20 build: custom formats reach every dropdown,
  size/PAR follow, project + node selections survive save/reload — all OK).
  Two gaps fixed: (1) a freshly created generator / Reformat showed PC_Video
  640x480 once switched to its Format mode, where Nuke preselects root.format —
  `Node::findPluginFormatKnobs` now sets the choice to the project format on a
  never-touched knob (sampled before `refreshFormatParamChoice` moves the
  default) and pushes the size/PAR through the new `applyFormatToPluginKnobs`
  even while the choice is hidden; that helper also calls
  `computeHasModifications()`, since a blocked set left the size unmodified and
  therefore unserialized (it came back as the plugin default on load while the
  choice still named the format). Loaded, pasted and user-edited nodes keep
  their selection; a list refresh never touches it. (2) `AddFormatDialog`
  turns spaces in the name into underscores: the format is stored and re-read
  as "<name> <w>x<h> <par>" split on whitespace. Still open vs Nuke: per-user
  formats across projects, format offsets, proxy format, Python edit/delete.
- **CameraTracker: working state saved with the project (2026-09-20)** — user
  request: a reopened scene came back with an empty tracker and the solve had
  to be redone. Everything the node held outside its knobs — the 2D tracks
  (markers, error, pattern size), manual-track ids, planar quads with their
  user keys and baked ids, the solved cameras and 3D points, hasSolution /
  solve error, and Set Origin / Ground / Scale — now lives in a hidden
  multi-line string knob **`trackerState`** (one text record per line, see
  `CameraTrackerNodePrivate::serializeState`). `syncStateKnob()` rewrites it
  after every button (RAII guard at the top of `knobChanged`) and after every
  mutating viewer edit (pen-up ending a marker drag / pattern resize / planar
  draw or corner edit; a new manual track); `onKnobsLoaded` and
  `knobChanged(trackerState)` (undo / paste) restore it, skipping an identical
  blob so the double fire on load is a no-op. Restore invalidates the viewport
  cloud cache and writes "Restored N tracks, solve (...)" to the Status line.
  Pixels are stored at 1/1000 px, 3D values with 9 significant digits; unknown
  record tags are skipped. Cost: a few MB of .ntp text for thousands of
  tracks over hundreds of frames (compress later if it matters).
- **3D viewport F: selection before point cloud, outlier-tolerant cloud fit
  (2026-09-20)** — user report: with a tracker solve shown, F never framed the
  selected object. `keyPressEvent(Key_F)` tried the point cloud first and only
  fell through to the selected node when there was no cloud. Precedence is now
  selected cloud points → selected node → whole cloud → reset; the whole-cloud
  fit uses the 2nd..98th percentile per axis (`std::nth_element`) instead of
  the stored bbox, which a few flung-off solve points stretched until the real
  scene was a dot; non-finite points are skipped; one `fitBox` lambda serves
  all three paths with the same 2.5× radius fit factor.
- **Tracker node: knob changes dropped without a viewer + solve/export
  diagnostics (2026-09-17)** — `TrackerNode::knobChanged` returned before
  forwarding to the `TrackerContext` whenever no viewer held the node's
  overlay (`getCurrentViewportForOverlays()` null: a 3D viewport or another
  node focused, panel-only, headless). Motion Type / Reference Frame changes
  and the **Export** button were silently ignored in that state — the likely
  cause of "the export doesn't always work". Now the viewer-bound tools are
  skipped but the context still gets the change. Plus `trackerLog()`
  (TrackerContextPrivate) writing one line per step to the Error Log and
  stderr: solve skipped (no tracks / Motion Type None), solve start (tracks,
  enabled tracks, keyframe range, reference frame, motion + transform type,
  tracks enabled at the reference frame — WARNING when 0), solve end (valid
  frames, max fitting error, frames with no enabled track, WARNING when the
  reference frame has no valid transform), export (node, linked/baked, motion
  type, invert, keyframe count — WARNING + dialog when the transform has no
  keys or is out of date). CameraTracker's Tracker export now also moves the
  Reference Frame inside the exported tracks' range when it was outside, and
  kicks the automatic transform solve. Note: the transform solve is
  asynchronous (progress + queued end callback), so a baked (Link off) export
  pressed before it finishes is identity — the dialog now says so.
- **CameraTracker → Tracker node export (2026-09-17)** — Export tab, Outputs:
  **Create Tracker From Selected Tracks** builds a stock Natron Tracker node
  (`CameraTracker_Tracker`, input = this node's plate) with one marker per
  selected 2D track: the cloud points selected in the 3D viewport map to their
  tracks, plus the selected manual track; with nothing selected, every manual
  track. Each marker's centre is keyed on every tracked frame
  (`setValuesAtTime`, Y-up canonical coords as drawn in the viewer) and the
  marker is disabled before its first / after its last frame so a stabilize
  or match-move does not drag on a held end value. Labels `manual_<id>` /
  `track_<id>`. Purpose: the 2D roto/paint link Nuke does from a Tracker —
  a manual track placed where the paint goes anchors the 3D solve AND drives
  the roto through the Tracker's stock exports (Transform stabilize /
  match-move, CornerPin) or an expression link on the stroke's Transform.
  Verified headlessly (imported tracks → 2 markers, per-frame keys, enabled
  windows, plate connected); GUI pass pending.
- **FastVolumeRender particle light (2026-09-17, QUICK COMMIT — needs proper
  testing; the user had not GUI-tested it when committed)** — sparks / tracers
  passing through fog. Particles from any `ParticleProvider` wired directly
  into a Scene3D/Group3D upstream of the node are (1) splatted into the flames
  grid as emission (kernel `(1-q)^2`, amplitude intensity x emission x alpha x
  luminance) so the fire path draws the glowing core and lights nearby smoke,
  with **Emission Detail** giving the emission grid its own finer transform
  (the core bakes an affine density-index -> flames-index map `fidx()` into
  the WGSL, so the two grids no longer have to share a resolution), and
  **Particle Motion Blur** streaking each particle from `p - v*shutter` to `p`
  as N sub-splats of 1/N energy; and (2) optionally made real point lights
  (**Particles As Lights**): `MAX_LIGHTS` 8 -> 128 (uniform block 144+80*128 B,
  shadow-grid buffer capped to the 128 MiB storage binding by dropping trailing
  lights), per-light **Range** (`LightDesc::range` -> `GpuLight.dir.w`,
  half-intensity distance, hard window at 8x range) with an out-of-reach cull
  in both the light-grid pass and the march so hundreds of small lights stay
  interactive, **Particle Light Intensity** normalised so 1 = one Light3D at
  intensity 1 shared across all particles by weight, and the light slots spread
  evenly along the stream (stride pick, skipped neighbours' energy folded into
  the kept light) rather than the brightest particles, which were all the
  newborns at the emitter. Scene lights keep priority; particle lights are
  beauty-only (not in light-group planes); colour is luminance-only through
  the fire ramp. Headless spark-through-haze frames looked right; GUI test,
  AMD/Intel shader compile, and a look pass against the emissive-only path are
  still open. Plan in the local `Engine/Dev/Research_ParticleLasers_FastVolume.md`.
- **Path3D rail + Camera3D "path" input (2026-09-16)** — step 3 of the
  camera-controls plan. New node **Path3D** (3D menu; `PathProvider`
  interface in `Engine/Dev/Scene3D/PathProvider.h`): a Catmull-Rom curve
  through control points kept in a hidden `pointsData` knob ("x y z" per
  line); Add Point continues the last direction, Delete Point, Selected
  Point, Closed. The selected point's position is mirrored into
  translateX/Y/Z — the names the viewport gizmo reads and writes — so the
  stock gizmo drags control points with no gizmo changes (undo works through
  the existing GizmoTransformUndoCommand). The viewport draws the curve, the
  dim control polygon, the points (selected = white) and a direction arrow
  at u = 0 (`drawPathNode`, new `eSceneNodePath` scene-node type, identity
  local matrix); clicking a point of the selected Path3D sets Selected Point
  (`pickPathPointAtPosition`, tried before the point-cloud pick).
  `evalPath(u)` is arc-length parametrised (32 samples per segment,
  cumulative table cached by the points string), so keying u 0 -> 1 gives
  constant speed; closed paths wrap. Camera3D gains a second optional
  input, **path**, and a Path group on the Motion page: **Follow Path**
  (position from the rail at **Position Along Path**, keyed translate
  ignored) and **Align To Path** (aim along the tangent, keyed roll kept;
  Look-at overrides it). Layer order: path -> look-at -> push-in ->
  handheld. `cameraFrameFromForward()` now serves both look-at and align.
  Verified headlessly: Add/Delete/translate edits round-trip through
  pointsData; a camera riding a 3-point rail with look-at at the origin
  frames the card from three different positions at u = 0 / 0.5 / 1.
  Remaining step: dragging keyframe dots on the motion trail.

- **Camera3D Motion page: Handheld + Push-in layers (2026-09-16)** — step 2
  of the camera-controls plan. `applyMotionLayers()` runs inside
  `getCameraPosition` and `getCameraFocalLength`, so the 3D viewport,
  ScanlineRender (including its sub-frame motion-blur samples), Cycles,
  CyclesRenderPass and GeoBuilder all see the same modified pose while the
  keyframes stay untouched. **Handheld**: three-octave value-noise fBm along
  time (same construction as Volume3D's noise; per-channel offsets
  decorrelate pan / tilt / roll / x / y / z) with Amount (animatable, ramp
  it), Rotation (deg), Translation (camera-space, forward at half weight),
  Frequency (Hz at the project fps), Roughness (octave weight ratio: 0 =
  slow drift, 1 = nervous), Roll Weight, Seed. **Push-in**: Dolly moves the
  camera along its own view axis (-Z through RotationConventions::compose)
  by Distance between Start and End frame with a Linear / Ease In-Out /
  Ease In / Ease Out curve; Zoom adds Focal Change (mm) instead, so a
  dolly-zoom is Zoom + keyed position. All renderers already declare
  frame-varying, so the time-dependent noise renders per frame. Verified
  headlessly through Cycles: layers off -> frames 1/2 identical; handheld
  -> frames differ from each other and from off; dolly and zoom -> the card
  grows from 1160 px wide at frame 1 to the full frame at frame 50.
  **Look-at** (same day): Camera3D gains one optional input, **target**; the
  Look-at group aims the camera at that node's position (a CameraProvider's
  pose or its translate knobs, through Dots) or at Point X/Y/Z, with
  **Weight** blending the aimed forward against the keyed forward (1 =
  locked on; animate it to pick up / let go). The keyed roll is kept by
  post-rotating the aimed frame about the camera's own z; world Y is the up
  hint (world Z when looking straight up or down). Order inside
  applyMotionLayers: look-at (rotation) -> push-in along the *aimed* axis ->
  handheld, so the shake drifts around the subject. Verified headlessly:
  a camera keyed 90 deg away frames nothing; Point and Target-input modes
  both frame the card identically (930x620 alpha bbox). The Path3D rail
  and dragging keys on the trail are the remaining steps.

- **Camera3D motion trail in the 3D viewport (2026-09-16)** — step 1 of the
  camera-controls plan (survey: AE wiggle / Blender noise modifier + Follow
  Path / C4D Motion Camera / Maya editable motion trails). When a Camera3D is
  selected, `Viewport3D::drawCameraMotionTrail` draws the path its keyframes
  produce: the six transform knobs' curves give the key span, the camera is
  sampled once per frame through `getCameraPosition`, drawn as a line strip
  with a small dot per frame, a large white dot on every translate keyframe
  and a green marker at the current frame; depth test off so it reads
  through geometry. World space (drawn before the node's matrix push); a
  camera under a Group3D uses the parent's world matrix at the current
  frame only. New display-only knob **Show Motion Trail** (Lens page, default
  on); cameras without it (ReadAlembicCamera) draw none. Next steps in the
  plan: drag keyframe dots on the trail; a Path3D rail + position-along-path;
  a Camera Motion tab (handheld noise / push-in / look-at) layered inside
  getCameraPosition so every consumer and motion blur pick it up.

- **Templates > 3D > Fast Volume Render (procedural cloud) (2026-09-15)** —
  the user's fastVolume.ntp reference scene as a menu template, so it ships
  with the build instead of living in the local demo_scenes folder: Volume3D
  cumulus (resolution 200, density 35, noise + erosion, flattened) lit by a
  blue key and a red fill → Scene → FastVolumeRender (sigma 0.486, light
  factor 2) → Viewer, camera at z 14.4. A pathless ReadVDB beside the cloud
  marks where a fire/smoke .vdb sequence goes (none shipped). Same
  runTemplatePython pattern as the other templates; graph verified headlessly.
  (demo_scenes/Act5_FastVolume.ntp, local only, is the same rig as a project.)
  The old **VDB Fire / Smoke** template (ReadVDB + dome + CyclesRender, no
  file) is removed at the user's request — the new one carries the ReadVDB
  slot, and Cycles volume rendering is a knob change away from it.

- **3D viewport: shape / material preview textures are cached by key
  (2026-09-11)** — user report: the 3D viewport crawls as soon as an image
  is attached to geometry (CheckerBoard on the img input of Sphere3D,
  Cube3D and Card3D). `updateCachedTexture()` on the four primitives and on
  Material3D fetched the img input at full resolution (`getImage`, a
  1920x1080 render or cache pull) and downscaled it to 512 on *every*
  viewport paint, for every shape — three full-frame fetches per redraw in
  that scene. Nothing in the recent commits touched that path; the cost was
  there all along and shows the moment several shapes share a plate. They
  now compute `materialTextureCacheKey()` (img-input hash + frame +
  connected Material3D and its diffuse input) and return early when it
  matches the published texture, so a paint with nothing changed costs no
  input fetch at all; editing the input, scrubbing, or reconnecting a
  material rebuilds it. Cycles img-input bake path unchanged (Card3D
  regression render still a 1036x1036 circle in the alpha). That alone was
  not enough: a paint-timing readout on the user's machine still showed
  ~70 ms per textured shape per paint, all of it in the draw — every paint
  re-encoded the 512x512 preview to sRGB, uploaded a brand-new GL texture
  (driver-side float -> 8-bit conversion) and deleted it. The viewport now
  keeps the uploaded GL textures across paints (`bindPreviewTextureCached`,
  keyed by pixel pointer, validated by size + sparse content checksum, idle
  entries freed, cache dropped on GL context recreation), used by all five
  textured draw paths (mesh / card / sphere / cube / cylinder, incl. the
  Project3D / MergeMat layers). User-verified: idle paints 0.3 ms with three
  textured shapes (was 210 ms); ~30 ms per shape only while the CheckerBoard
  is animating, i.e. when the texture really changes. ReadGeo / ReadAlembicArchive /
  GeoBuilder go through the shared mesh path, whose textures come from
  Material3D (keyed above), UVProject or Project3D — the latter two got the
  same key (input 2 / input 0 hash + frame), so a projection setup on a
  large mesh no longer re-fetches its plate every paint either. And for textures that DO change every
  frame (a projected plate sequence): `uploadPreviewTextureSRGB` now encodes
  through a 4096-entry sRGB lookup and uploads 8-bit RGBA8, instead of a
  per-pixel pow into a float buffer that the driver then converted, so a
  changed 512x512 texture costs a couple of ms rather than ~30. Same look:
  the driver's float->8-bit clamp is what the LUT does explicitly.

- **DeepReformat: output format follows the size knobs (2026-09-10)** — user
  report: DeepReformat after DeepRecolor "didn't reformat", the viewer showed
  the bottom-left 1280x720 of the result inside an HD format box. The deep
  and the RoD were right (headless: 320x180 -> 640x360 and 1920x1080 data
  windows, content scaled), but the output FORMAT comes from
  `getPreferredMetadata`, which Natron only re-runs on a metadata refresh —
  a knob change alone never triggered one, so the format stayed at the
  input's and the viewer clipped the picture to it. A `knobChanged` on
  format / width / height / resize type now calls `refreshMetadata_public`,
  like CyclesRenderPass and ReadGeo do for their size knobs. Verified:
  `getOutputFormat()` follows the knob (640x360, then 1920x1080). The
  user's workaround (a Reformat on the beauty Read before the DeepRecolor)
  worked because the input's format change did trigger the refresh.

- **DeepRead holds outside the sequence range (Deep Merge button check,
  2026-09-09)** — user report: the CyclesRenderPass *Deep Merge* button
  "didn't load the deep". Headless check: the button builds Read + DeepRead
  -> DeepRecolor -> DeepMerge correctly, DeepRead probes the `_deep.####.exr`
  sequence (frames on disk, channels) and the flattened DeepRead and
  DeepMerge match the beauty exactly. The real gap: the beauty Read holds
  before/after its range and loads the nearest frame when one is missing (its
  defaults), while DeepRead substituted the timeline frame verbatim and failed
  "Cannot open file" — so with the timeline anywhere outside the rendered
  frames (project at 1001, pass rendered 1..N) the beauty showed and the deep
  did not. `resolveRenderPath()` now clamps to the frames on disk and falls
  back to the nearest existing frame (render + RoD); verified at frames 50
  and -3 of a 1..2 sequence. If the button says "no deep sequence in vNNN",
  Deep was not ticked on the AOV tab when that version was rendered.

- **CyclesRenderPass: light-group AOVs viewable, no layers for inactive lights
  (2026-09-09)** — audit of light groups against the pass node. The renderer
  already makes one `Combined_<group>` buffer per Light3D *Light Group* and
  the plain CyclesRender exposed them as `LightGroup <group>` planes, and
  Render to Disk wrote them as `LightGroup_<group>` EXR layers (verified:
  key + fill layers sum exactly to the beauty). But the pass node's own
  output declared only the tickbox AOVs, so the viewer's layer menu never
  showed the groups — rendered, then dropped. `activeLightGroupsRP()` now
  declares a plane per group of every light ticked under Active Lights
  (scene input walk via `enumerateSceneLights`), `passNameToPlaneRP` maps
  `Combined_<g>` -> `LightGroup_<g>` like CyclesRender, and the plane fill
  matches those buffers by name. Renderer side: the group scan now honours
  the Active Lights filter, so an unticked light no longer yields an
  all-black `LightGroup_` layer in the EXR (and no wasted pass buffer).
  Verified headlessly: planes `LightGroup key`/`fill` appear once ticked,
  key-only pass writes only `LightGroup_key`. Dome lights (user report, same day): a
  dome is the Cycles *background*, not a light object, so its Light Group
  never reached the kernel and its layer stayed black; the dome setup now
  puts the group on `scene->background` (cleared at every scene sync so a
  removed dome stops feeding it). Verified: dome + key layers sum exactly to
  the beauty. Second report: a dome with **Renderable** off still showed its
  HDRI in the layer. Transparent film only skips the background in the
  beauty; the kernel still evaluates it for camera rays when the Env
  (Background) pass is on and writes it to the dome's group. The background
  now drops camera-ray visibility when the dome is not renderable (Blender's
  World > Ray Visibility > Camera), so the evaluation returns black; the
  layer keeps the dome's lighting on objects and the alpha is unchanged
  (verified: background corner all zero, dome + key = beauty).

- **DeepToPoints keeps HDR colour; 3D viewport shows points display-encoded
  (2026-09-09)** — audit of the Blender-deep -> DeepToPoints -> points chain.
  Colour is scene-linear end to end (DeepRead converts nothing, DeepToPoints
  unpremultiplies, PointsToParticles/ScanlineRender/Cycles pass it through),
  which is right. Two fixes: DeepToPoints no longer clamps colour to [0,1]
  (emission/highlights from a deep render were flattened to 1.0 before they
  reached PointsToParticles; verified headlessly: a 5.0 constant now renders
  as 5.0 through Cycles particles, was 1.0). And Viewport3D::drawPointCloud
  drew the raw linear floats while geo textures get the sRGB OETF
  (`uploadPreviewTextureSRGB`), so clouds read dark next to the 2D viewer and
  next to textured geo; it now builds a display copy of the colours (clamp +
  same OETF, cached per cloud, the provider's shared buffer is untouched).
  Under the ACES config DeepRead still tags nothing, so deep data is taken as
  the reference space rather than converted from linear Rec.709 like a Read
  would — small primaries mismatch, noted, not fixed.

- **GeoBuilder: 2D grids drawn in the viewer, projected through the camera
  (2026-09-09)** — the part the user actually wanted first (the slice-1 shape
  panel below was built before that was clear; it stays, parked). With the
  node's panel open, **Add Grid** then click four corners over the plate in the
  2D viewer, going around the shape; the grid appears after the fourth click,
  subdivided Rows x Columns, corners draggable, clicking a corner selects that
  grid. Grids live one-per-line in a hidden `gridsData` knob (project save,
  undo, one step per drag). The node passes its **src** input straight through
  (isIdentity to input 2, RoD follows it) so viewing it shows the plate. With
  a camera on **cam** and **Planar** on (default), the four corners are
  projected through that camera *on the frame the grid was drawn* onto the
  chosen **Plane** — Ground (XZ, y = Offset), Front (XY), Side (YZ), or Facing
  camera at Offset units — and the grid becomes a flat card in the node's mesh,
  rows x cols quads spanning the four world corners, so it renders through
  Scene3D like any geometry and stays put in the world as the camera moves.
  The viewer then draws the rows/columns by re-projecting the 3D card through
  the camera at the *current* frame, i.e. in true perspective instead of the
  plain 2D lerp — that is the "planar / flat surface" behaviour the user asked
  for after a hand-drawn grid looked wonky. Dragging a corner on another frame
  than the grid's own puts it on the plane through that frame's camera and
  stores it as seen from the grid's frame, so the card and the corners never
  disagree. Verified headlessly: a ground grid drawn over pixels x 400–1500,
  y 150–500 renders through Cycles as a trapezoid whose alpha bbox is exactly
  1100 x 350 pixels in the same place.
  Same-day follow-ups after the user's first GUI session: a **Status** line on
  the Grid page says why nothing projects (no cam, no grid, not planar) and
  the mesh re-solves lazily — `getMeshData` compares a hash of the cam/src
  inputs and rebuilds when the camera moved, so the 3D viewport and renders
  follow without an edit; an **Extend** slider (0.25–10, per grid, serialised
  as a 16th field) scales the card about its centre so a ground grid can grow
  into a shadow catcher while the corner handles stay where they were drawn
  (the overlay draws the extended card plus a dim outline of the drawn quad);
  and the slice-1 **Shapes** page is parked behind `kShowShapesTab = false`
  (its knobs are not created — a secret page still shows its tab — every
  code path tolerates the missing knobs, and `shapesData` moved to the Grid
  page hidden so old projects still load).

- **GeoBuilder, slice 1 (2026-09-09)** — a new node for building simple
  geometry for a shot, our take on Nuke's ModelBuilder (research + slice plan in
  `Engine/Dev/Research_GeoBuilder.md`). It owns a list of primitive shapes —
  card, cube, sphere, cylinder — each with rows/cols, size (+ height for the
  cylinder) and its own T/R/S; Add buttons append one, the Shape dropdown picks
  which one the "Shape" knobs edit, Duplicate/Delete manage the list, and the
  node-level Transform page moves the whole model. The list is the node's state,
  serialised one-shape-per-line in a hidden `shapesData` knob, so it saves,
  undoes and scripts like any knob. The union of the visible shapes is one mesh
  (quads + triangle pole fans and caps, CCW-from-outside winding, per-face-vertex
  UVs, wireframe edges), rebuilt on every edit and published as an immutable
  snapshot. To make it render everywhere without four new branches, a
  `MeshProvider` interface (`getMeshData(time)`) now sits in front of ReadGeo, and
  SceneGraph, ScanlineRender, Cycles (mesh build + motion-blur fetch) and the
  3D viewport's fallback cast to it instead of to ReadGeo — so GeoBuilder, and
  any future mesh source, plugs in with the interface plus the usual
  translate/rotate/scale/uniformScale knobs. One material (same knobs as ReadGeo,
  `mat` input override). Inputs cam / src / geo are reserved for the next
  slices (bake to OBJ / Project3D, vertex-edge-face editing, plate alignment).
  Verified headlessly through Cycles: four shapes added and edited through the
  knobs render as a cube, sphere and cylinder standing on a card.

- **Primitives in Cycles: img input with alpha, own meshes (2026-09-08)** — a
  Card3D fed from its img input rendered in Cycles as an opaque, square,
  base-colour quad while the 3D viewport and ScanlineRender showed the image
  with its cutout; Sphere3D, Cube3D and Cylinder3D had the same gap, and a
  Cylinder3D rendered in Cycles as a *box*. All present since the Cycles
  integration. Two causes: the Cycles mesh switch built its own unit
  primitives (unit quad, so no card aspect; box for the cylinder) instead of
  the nodes' `generateXMesh` that the viewport and ScanlineRender draw; and
  Cycles textures only from files while nothing baked a primitive's img input
  (Material3D bakes its own map inputs; the shapes never did), so an
  image-fed shape had no texture at all. Now: `MaterialTextureBake.h` (impl in
  Material3D.cpp) bakes an input to a temp RGBA EXR — premultiplied, half,
  zip; Material3D's Radiance HDR writer has no alpha, hence a second writer —
  re-done only when the input chain's hash or the time changes; each of the
  four shapes overrides `getMaterialTextureFile` (baked file when the Texture
  File knob is empty), reports a linear colorspace for it, folds the input
  hash into the scene hash, and answers the new `MaterialProvider::
  getMaterialTextureUsesAlpha`, which makes createMaterialShader mark the
  image node's alpha associated and link its Alpha output to Principled Alpha
  when no Opacity map is set. `MaterialProvider::bakeImageInput` is the hook
  CyclesPassRender calls next to the Material3D bakes. The Cycles mesh switch
  takes every primitive from `sceneNodeAs<Node>(sn)->generateXMesh(time,…)`
  with its UVs; the old static generators stay as the no-source fallback. An
  explicit Texture File or a connected material still wins, as before.
  Verified headlessly with a 2:1 PNG carrying a disc alpha: the card renders as
  a circle (fill 0.79 of its bbox, transparent outside), the cube shows the disc
  cut out of every face with the interior visible through the holes, the sphere
  and cylinder wrap it with the transparent regions cut away. Found on the way:
  WritePNG under an ACES config defaults its output colorspace to the `default`
  role the CG config lacks and the write fails — recorded in TODO.md.
  **Regression caught the same evening (user report: a hole in the sphere):**
  handing Cycles the nodes' meshes and letting it average smooth normals
  itself gave a dark pinch at the pole and a seam line down the sphere — the
  lat/long generators duplicate the pole vertices (one per column) and the
  u=1 seam column, so the per-vertex averages disagree there; the old built-in
  Cycles sphere shared those vertices, which is why it never showed. Fixed in
  1a5e7081a by passing the generators' analytic per-vertex normals as
  `ATTR_STD_VERTEX_NORMAL`, and — because Cycles derives the geometric normal
  from the winding and flips the shading normal on back-facing hits, which
  turned the sphere black once real normals were supplied — by re-winding
  each triangle to agree with its normals. Per triangle, not per mesh:
  Cylinder3D winds its caps opposite to its wall. Cube faces and cylinder
  caps come out flat, spheres and walls smooth, all three verified headlessly
  under a point light from above.

- **Read: an empty Read given a file never guessed its params (2026-09-07)** —
  `app.createNode("Read")` then `filename.set("x.jpg")` (or cancel the file dialog,
  then browse) left File Colorspace on `scene_linear`, and premult / components /
  frame range at their defaults, while `app.createReader("x.jpg")` guessed
  everything. Traced with file-logging through `KnobHolder::endChanges`: the
  decoder's knobs are held by the ReadNode wrapper, so a decoder created in
  response to the file knob changing binds its `filename` param to the knob that
  already holds the new path; `setValue` is a no-op, no instanceChanged reaches
  the plugin, and `guessParamsFromFilename` never runs. Pre-existing (reproduced
  on the 08.05 release). `ReadNodePrivate::createReadNode` now notifies the
  decoder explicitly when the knob already held the path — the same call its
  same-decoder branch already made — and skips it on project load so serialized
  first/last frames survive. The mechanism written into TODO.md that morning
  (a reason-code mismatch) was wrong and has been replaced.
  Fixing it exposed that ReadPNG's own sRGB lookup also knew only the classic
  config names, so a PNG under an ACES config ended on an unknown name; the
  ACES texture-space names are now in both of its sRGB branches too
  (`tools/win-build/patches/openfx-io.patch`, BUILDING.md §3b).

- **ReadVDB + Volume3D: Uniform Scale (2026-09-07)** — the two 3D sources that
  still lacked it (Volume3D spotted by the user during the GUI test; folded into
  `getVolumeParams`, which the shape hash, the viewport matrix and every renderer
  read, so no consumer changed). Added to the Transform page with ReadGeo's range (min 0.0001, display
  0.001–10, since EmberGen/Houdini caches are often authored in cm or mm) and
  folded into `ReadVDB::getTransform`, which is the single path every consumer
  already takes: SceneGraph builds `sn.worldMatrix` from it for the 3D viewport,
  Cycles and FastVolumeRender, and ScanlineRender's volume bbox reads it too.
  FastVolumeRender keys its GPU brick upload on that matrix, so a change
  re-uploads without a separate key change. Also re-ran the digit-suffix
  frame-substitution sweep from 08-22 across Engine/Dev: still clean (DeepRead
  and the render-pass writer only substitute an explicit `####`; ReadGeo and the
  Alembic readers have no per-frame filename handling).

- **Read: OpenImageIO 3 colorspace names (2026-09-07)** — every Read of an
  8-bit JPEG/TIFF (anything decoded by ReadOIIO; PNG goes through ReadPNG) came
  up with File Colorspace `srgb_rec709_scene`, a text field instead of the menu,
  and `Color space 'srgb_rec709_scene' could not be found` — including the
  albedo Read the Megascans loader creates. OpenImageIO 3.x tags files with the
  built-in OCIO config's canonical names (`srgb_rec709_scene`, `lin_rec709`,
  `g22_rec709`, …) where 2.x wrote `sRGB` / `Linear`; openfx-io's
  `guessColorspace` only knew the legacy hints and wrote the new name straight
  into the knob, which Natron's classic configs (blender / nuke-default) do not
  have. Shipped like this since the first OIIO-3 build (06.14). Fixed in
  `tools/win-build/patches/openfx-io.patch` (documented in BUILDING.md §3b): a
  name→legacy-hint table applied when the active config lacks the raw name, the
  ACES texture-space names added to the sRGB lookup, and a safety net that
  re-guesses as an unlabelled file whenever a hint resolves to a name the config
  lacks — so the bit-depth default applies instead of an error. A related
  pre-existing quirk (an *empty* Read later given a JPEG never guesses at all)
  is recorded in `Engine/Dev/TODO.md`.

- **Megascans asset loader + the material slots it needed (2026-08-21/22)** —
  **Templates → 3D → Megascans Asset…** turns a Quixel Bridge folder into a wired
  graph: pick a mesh from a tris-labelled list, get ReadGeo + Material3D with
  albedo through a Read (gradeable in comp) and the data maps as file paths.
  Handles both layouts Quixel ships — flat "3d asset", and "3dplant" with
  variations in `VarN/` subfolders and maps split across `Textures/Atlas` and
  `Textures/Billboard` — reading the asset `.json` (two different schemas) for
  tris/variation/LOD but discovering files from DISK, since a download contains
  only what was ticked in Bridge. It also absorbs the traps: Megascans meshes are
  authored in **centimetres** (0.01 on the ReadGeo), a connected image input is
  baked to a **linear** `.hdr` so Diffuse Colorspace must say linear, and per-LOD
  normal maps must match the chosen LOD. FBX-only folders are told to re-download
  as Alembic/OBJ — ReadGeo reads those two, and the Autodesk FBX SDK is
  GPL-incompatible for a shipped binary.
  **Material3D** gained Specular, Displacement (+Scale/Midlevel), Opacity
  (+Invert) and Translucency (+Amount) — see NODE_REGISTRY for how each maps onto
  Principled, and why displacement is bump-only and translucency is a mixed
  Translucent BSDF rather than subsurface.
  **Two cache-correctness fixes fell out of it.** The scene hash enumerated a
  hand-written list of material getters, so a graded albedo (baked to a temp file
  whose PATH never changes) and every map knob added since were invisible: the
  render was skipped and the previous frame stayed on screen. It now folds in the
  material node's own `getHash()`, the six input chains' hashes, and the source
  geo node's hash. Separately, `resolveTextureFrame` rewrote the last digit group
  of any texture path with the current frame — silently loading `Normal_LOD1`
  when you asked for `Normal_LOD3`, and mangling the baked-albedo filename into
  one that never existed (the surface rendered pink). Animated textures must now
  say `####` or `%04d`. Same root mistake as the ReadVDB fix below; swept the
  tree afterwards, and the only other copy is in the retired
  CyclesRenderPassManager.

- **ReadVDB single-frame + offset fixes (2026-08-21)** — `resolveFramePath`
  substituted a frame number into any filename ending in digits, so a one-off
  `smoke_0000.vdb` or a versioned `fire_v003.vdb` was read as a sequence and
  failed — everywhere except the 3D viewport, whose preview paths quietly fall
  back to the un-substituted name (which is why it looked like a FastVolumeRender
  bug). `detectSequence` now decides once per file pick by counting matching
  siblings on disk. Frame Offset's slider reached only ±100 (a 1001-based
  timeline over a 0000-based sequence needs −1000) and had no tooltip; both
  fixed. The OpenVDB exception now reaches the persistent message instead of
  stderr, which a GUI launch never shows.

- **Scene3D / Viewport3D quality-of-life (2026-08-22)** — **Uniform Scale** on
  ReadGeo, honoured by `SceneGraph::rebuild`'s generic branch and
  `ScanlineRender::extractGeometry` (only the Alembic-archive branch read the
  knob before, so it was inert on every other node type); **Frustum Display
  Length** on ReadAlembicCamera, since Viewport3D already looked the knob up by
  name and imported cm-scale shots left the 3.0 default gizmo invisible. And a
  **two-viewport gizmo fix**: dragging geo in a look-through view jumped whenever
  a second 3D viewport was open. Two causes — `ImGui::CreateContext()` was called
  without ever storing the pointer or calling `SetCurrentContext`, so both
  widgets shared one context; and ImGuizmo keeps a single FILE-STATIC `gContext`
  (view/projection, screen rect, in-progress drag) that cannot be split per
  widget at all. Each viewport now owns an ImGui context, and the viewport last
  clicked owns the gizmo — so the manipulator appears in one view at a time,
  which is the price of that shared static.

- **Cycles transform motion blur (2026-08-17)** — Cycles blurred deforming
  geometry (vertex positions sampled at shutter open/close) and particles, but
  anything driven by a *matrix* rendered frozen: a keyframed geo node, an
  animated Group3D parent, or a rigid Alembic carrying a baked xform never moves
  a vertex, so there was nothing for the deformation path to see. Object
  transforms are now sampled too — `prepareCyclesPasses()` rebuilds the
  SceneGraph at shutter open/close (the rebuild resolves the whole parent chain,
  so group animation comes along for free) and passes per-node world matrices,
  keyed by `SceneNode::name`, to `CyclesRenderer::setMotionTransforms()`; the
  mesh object then gets `set_motion({open, centre, close})` in the same 3-step
  layout the ParticleInstance branch has always used. The two mechanisms
  compose, so a deforming mesh that is also moving gets both. Static meshes are
  skipped (no motion arrays allocated), the shutter matrices feed the render
  hash so a stale streak can't survive in cache, and the centre-time rebuild is
  done LAST because the provider mesh getters mutate shared state in place.
  Verified headlessly: a keyframed Cube3D differs by 125,152 px (6.04% of frame)
  between blur off/on, while the same scene with the cube static is
  bit-identical. Camera, volumes and lights still take a single centre
  transform — a keyframed camera does not blur yet.

- **Shuffle2, RV integration, camera freeze + first portable releases (2026-08-01..05)** —
  DevShuffle label renamed **Shuffle2** (plugin ID unchanged — projects load).
  Read/Write **Open in RV** hardened: modal error dialogs (persistent messages were
  cleared by the next render before they could be read), exe-existence check,
  [Project] variable expansion, RV's bin dir as working directory; NATRON_RV_PATH
  env var pre-fills the knob. **Freeze at Frame** on ReadAlembicCamera: a built-in,
  non-destructive camera FrameHold (freeze + frame + Use Current Frame button) —
  all time-based getters redirect, so viewport/ScanlineRender/Cycles/Project3D pin
  to the held frame (key deletion never sticks: the bake regenerates from the .abc;
  a 2D FrameHold can't remap provider-getter time). Particle templates: Rain
  removed, remaining prefixed "Temp -". Build/release: portable releases
  natron-2.6-2026.08.02 + .08.05 published (build-all.sh + runbook Part B/C);
  win-build fixes — cycles fork branch pin, alembic dep, un-prefixed OIDN module,
  wgpu auto-detect for FastVolumeRender (was silently missing from the first
  release asset).

- **Large-environment import + normals tooling (2026-07-29..31)** —
  **Alembic:** ReadAlembicArchive self-deadlock on load fixed (archiveMutex was held
  across the archiveReloaded emit; the tree-widget slot re-enters getEntryTree()
  synchronously); ReadAlembicCamera now normalizes scale out of the rotation matrix
  before Euler decompose (Maya exports bake unit-conversion scale — 78.5x on real
  assets — which clamped the asin term into a bogus ±90° rotate Y). **Viewport:**
  adaptive clip planes (far = max(10000, distance×400), near scales with distance;
  zoom range 0.01..50000 — the old fixed 0.1/500 clipped big terrains) and a new
  **Face Orientation** shading mode (front faces blue / back faces red via two cull
  passes, dim wire overlay; works on meshes + Card3D). **Normals:** `Reverse Normals`
  knob on ReadGeo + ReadAlembicArchive flips face winding (and the parallel
  per-face-vertex UVs) at the source, so viewport lighting, ScanlineRender, Cycles
  and Project3D front/back all agree; helper `reverseMeshWinding()` lives in
  MeshData.h. **ScanlineRender:** Project3D/MergeMat projections now render on
  ReadAlembicArchive geo — the archive multi-entry extract path never ran
  applyProjectorMaterial (projection showed in the viewport but not the render);
  layers are built once and stamped onto every entry's GeoData.

- **Deep workflow + stability sweep (2026-07-24/25)** —
  **Deep suite:** DeepRecolor now recolors RGB-less deep inputs (Karma DCMs carry only
  A/Z/ZBack — missing R/G/B channels are appended and filled from the flat Color input);
  DeepReformat declares its resized size as output format metadata (viewer display window
  follows the knob). **Houdini-style point blasting:** drag-select points in the 3D viewport
  and hit Delete — a Blast (Selection mode) is chained onto the displayed provider, seeded
  with the selection; each Delete chains another Blast (disable/delete one to restore that
  batch, Invert flips to keep-selected). Point clouds carry per-point source IDs (the deep
  sample index), so **`Blast::getDeepImage()` rebuilds the originating deep image minus the
  blasted samples** — a blasted cloud plugs straight back into DeepRecolor/DeepMerge/
  DeepFlatten/DeepWrite (use DeepToPoints Density 1.0 when blasting for edit).
  **DeepExpression 2.0:** Nuke-style per-channel expression node (temp-variable rows,
  rgba.red/…/deep.front/deep.back fields, RPN engine — operators, ternary, math functions,
  x/y/frame variables; writing a channel the deep lacks appends it). DeepFog registered.
  Memory-safety fixes: DeepMerge remaps merge inputs by channel NAME with a union output
  layout (previously strided input B with input A's channel count — heap over-read);
  DeepExpression/DeepFog count-pass/fill-pass mismatches (heap overflow) fixed.
  **Particles:** P0 thread-safety — Emitter/Spawn/ReadAlembicParticles gained the solver's
  mutex + immutable-snapshot contract; ScanlineRender multi-sample motion blur offsets a
  private copy instead of mutating the provider's shared snapshot (aborted renders could
  permanently offset the sim); viewport draws particles after opaque geometry (correct
  per-pixel occlusion). **Scene3D provider hardening:** geometry caches (ReadGeo /
  ReadAlembicArchive / Volume3D / ReadVDB) locked against reload-during-render; the seven
  texture-cache nodes (Card/Cube/Cylinder/Sphere3D, Material3D, Project3D, UVProject) now
  publish immutable `shared_ptr<const CachedTexture>` snapshots; Material3D bake paths
  locked. Fixes: Group3D→Dot→child now parents; ReadAlembicTransform FPS defaults to the
  project rate (matches Archive/Camera); ReadVDB loads after project reload; ReadGeo drops
  stale geometry on cleared path. Full audits (deep suite, particle system, provider sweep)
  ran across these sessions; remaining findings + fix tiers tracked in `Engine/Dev/TODO.md`
  and local notes.
  **Particle P1 batch A:** solver knob edits apply while parked on a frame (hash check
  before the fast path + live-slot reset); collision flags accumulate across substeps
  (Spawn On-Collision was missing ~75% of impacts); dead-ID tombstones stop solver-killed
  particles respawning at the emitter. **KillBox bounds volume:** optional Cube3D bounds
  input (full transform, rotated OBBs, gizmo-movable); OBB extents fixed to match the
  drawn wireframe exactly in KillBox AND Blast (both were 2×; Blast also ignored Uniform
  Scale/Size); Cube3D "Viewport Display" knob (Auto/Solid/Wireframe — Auto shows wireframe
  when feeding a KillBox/Blast bounds input). **Templates menu** reorganised into category
  submenus (3D / Particles / Project3D / Deep / HDRI placeholders) with a particle template
  pack: Sparks, Jet Exhaust, Heat Distortion (ST-distort heat-haze rig via IDistort), and
  Rain + Splashes.

- **CameraTracker matchmove suite (2026-07-07)** —
  The CameraTracker node (in-tree since inception but never built) was revived and developed
  across ~10 sessions in a separate worktree, then ingested here in one pass. **CameraTracker**
  (`Engine/CameraTrackerNode.{h,cpp}`): multi-scale bucketed Harris detect → predictive windowed
  KLT (~15 ms/frame at 4K) with adaptive re-detection → wide-baseline keyframes, RANSAC +
  dominant-motion moving-object rejection, Huber bundle with optional path-smoothness prior,
  two-stage solve, global re-triangulation, first-frame re-resect; focal from EXIF / footage
  self-calibration / bundle trust region; planar quad tracker (points-first homography from the
  point tracks, coplanar plane groups, manual-pin DOF ladder); manual tracking with drag
  magnifier, per-track pattern boxes and a native nested track table (**new knob type
  `KnobTracksTable`** + `KnobGuiTracksTable`/`CameraTrackerPanel`); scene orientation (set
  origin/ground/scale from picked points); validated at parity against a commercial matchmove
  ground truth (0.10% of path / 0.0028° rotation). **PointCloudGenerator** (new node): dense
  cloud from footage + a solved camera (multi-keyframe bidirectional tracking, N-view DLT).
  **LensWarp** (new node): undistort/redistort with the solve's exact libmv lens model
  (solve → undistort → pinhole comp → redistort workflow). Solver core: Huber loss +
  convergence fixes + smoothness prior in `libs/libmv` bundle, robust resection; **ceres
  un-crippled** (-O2/OpenMP/Schur — solves in seconds). Core fix: null-deref guard for
  overlay-bearing passthrough groups (`ViewerTabPrivate.cpp`). Viewport: provider-priority
  point-cloud display + selection push to Engine nodes. Known-open: one hard forward-motion
  clip collapses at init; planar corners-leaving-frame oscillation (fully-visible quads fine).

- **MergeMat node + Project3D Crop/Project-On in viewport & render (2026-06-24, pushed `79d1fb988`)** —
  **MergeMat** (`Engine/Dev/Scene3D/MergeMat.{h,cpp}`, new) is classic-Nuke's "Merge Material": a
  `MaterialProvider` with A (foreground) + B (background) inputs, an Operation knob (none/replace/over/
  stencil/mask/plus/max/min) + Mix, that layers multiple **Project3D** projections onto one geo and
  **chains** (MergeMat→MergeMat) for more. The renderer does the per-fragment compositing: ScanlineRender
  flattens the MergeMat tree into ≤4 projection layers (B first, then A over it) and composites them in
  the GLSL fragment shader (single-projector path widened to 4-layer arrays — separate samplers
  `u_projPlate0..3` to dodge dynamic sampler indexing in GLSL 330 — `mm_sampleProj` + `mm_composite`,
  occlusion stays layer-0-only); a lone Project3D = 1 layer so single-projection renders are unchanged.
  The fixed-function 3D viewport mirrors it **multi-pass** (one alpha-blended pass per layer, GL_LEQUAL +
  alpha-test so cropped pixels reveal lower layers), converted across all 5 geo draws (sphere/cube/
  cylinder/ReadGeo-mesh with on-demand vertex normals/Card3D). Same commit finished **Project3D Crop +
  Project-On (front/back)** honoring in BOTH viewport and ScanlineRender — the render shader discards
  culled/cropped fragments (transparent when cropping, grey unprojected geo when not, fixing the Back-mode
  opaque-black-block); the viewport uses clamp-to-border (clear/grey) + alpha-test + per-triangle facing
  cull (clean terminator). LIMITS: 4-layer cap; viewport blend ops over-exact / replace+plus approx /
  rest→over (render does them properly); Cycles falls back to the foreground material (future MixShader).
  Shipped same day (`4604e6b38`/`3bb76910d`): 3D-viewport **splitter-resize fix** + **live update on
  property-panel knob edits** (`Gui::redraw3DViewports`), **Uniform Scale** on all 4 primitive geos, and
  Card3D **Image Aspect** toggle (Nuke parity).

- **FastVolumeRender — real-time GPU VDB volume node (2026-06-18, ingested)** —
  A new built-in node sibling to CyclesRender: a wgpu-native compute ray-marcher that renders
  VDB smoke/fire (and procedural Volume3D) at interactive rates as a stand-in for Cycles
  volumes. Input 0 = a Scene (ReadVDB or Volume3D + Light3D(s), optionally under a Group3D),
  input 1 = optional Camera. Lighting comes from scene Light3D nodes (Distant = sun, Dome =
  ambient, multi-light Point/Spot/Area-beam each self-shadowed, fire-as-light); per-frame
  compression + uniform-buffer cache (look tweaks are draw-only); multi-plane AOVs incl.
  per-light-group passes. Gated `NATRON_FASTVOLUME`, depends on wgpu-native (external — see
  BUILDING.md); verified NVIDIA-only. Files in `Engine/Dev/FastVolume/` + build wiring. See
  `NODE_REGISTRY.md` for the full feature list + GPU-portability notes.

- **Volume3D — procedural cloud overhaul (2026-06-15→16)** —
  The procedural volume grew from "sphere/box" into a cloud toolkit: Sphere/Box base + an
  Enable-Noise toggle layering domain-warped FBM (Warp / Coverage / Edge Erosion / Edge Detail
  / Seed / Wind), a vertical density profile (Base/Top Flatness, Height Falloff) and
  Cumulus/Stratus/Cumulonimbus/Wispy presets. Per-voxel `volumeDensityAt()`, parallel z-slice
  generation, `getShapeHash(time)` caching. Feeds FastVolumeRender (GPU, density-only) as well
  as ScanlineRender and Cycles.

- **3D-viewport soft-splat previews for Volume3D + ReadVDB (2026-06-16)** —
  Both now preview as soft over-blended point-sprite splats (through the particle shader)
  instead of hard additive dots / a bare wireframe bbox. ReadVDB trilinearly samples the real
  density + fire grids on a coarse lattice (cached per path/frame/res via
  `getViewportDensitySamples`), smoke grey + fire via a black-body ramp, with a preview-only
  `viewportDisplayRes` slider.

- **ReadAlembicArchive 3D-viewport: locator fix + controls + frame-selected (2026-06-18)** —
  Fixed the giant locator "diamond" on baked-unit-scale archives: `Viewport3D::drawTransformNode`
  was re-applying `localMatrix` on top of the dispatch's already-applied `worldMatrix` AND
  inheriting the archive's baked scale — now drawn once at a constant per-axis world size.
  Added **Show Locators** + **Locator Size** knobs (new Display page, viewport-only). And **F
  (frame selected)** now fits the selection's real world-space mesh AABB (was the translate
  knob + a fixed distance), so it tracks the archive's user scale.

- **Gui 3D viewport renamed `DevViewport3D` → `Viewport3D` (2026-06-15)** —
  The viewport widget dropped its `Dev` prefix since it's a shipping feature,
  not an RnD node: `Gui/DevViewport3D.{h,cpp}` → `Gui/Viewport3D.{h,cpp}`,
  class `DevViewport3D` → `Viewport3D` (+ `DevViewport3DPrivate`, header guard,
  include, debug strings, on-screen overlay). Pure rename, no behaviour change.
  The `Viewport3DTab` wrapper and the user-facing "3D Viewport" tab label were
  already de-prefixed. (Older entries below pre-date the rename and have been
  swept to the new name for consistency.)

- **ScanlineRender: ambient fill colour control (2026-06-14)** —
  The previously hard-coded 0.15 ambient term is now a 3-component **Ambient**
  colour knob on the Output tab (Shaded mode). It multiplies the surface colour
  (ambient * albedo), so unlit / back-facing areas aren't pure black. Default
  0.15 grey preserves the prior look; set to black for no fill or tint for a
  coloured ambient. Wired into both the kBeauty (mesh/primitive) and kInstance
  (particle-instanced) shaders via a u_ambient uniform; no effect in Flat or
  Wireframe mode. (Transparency toggle is also built but held uncommitted pending
  a semantics review — see TODO.)

- **ScanlineRender: antialiasing level, overscan, and projection modes (2026-06-14)** —
  Nuke-ScanlineRender-parity controls on the Output tab.
  **Antialiasing** (None/Low/Medium/High = 1/2/4/8x MSAA; the sample count was
  previously hard-coded to 4x, now user-selectable and clamped to GL_MAX_SAMPLES).
  **Overscan** (pixels): the output RoD grows on all four sides and the frustum
  widens proportionally (aperture scaled per axis by paddedPixels/basePixels), so
  the original frame stays pixel-identical and the extra pixels reveal more scene
  — for downstream blur / transform / defocus. The output write loop already
  offsets by outBounds.x1, so the padded framebuffer maps 1:1.
  **Projection Mode**: Perspective (default) / Orthographic (parallel, sized by a
  new Ortho Width knob, height from aperture aspect; Depth AOV switched to a
  linear near..far mapping in ortho) / UV (rasterize each surface at its UV coords
  — gl_Position = uv*2-1 — to bake lit texture + Normal/Pref AOVs into the
  texture-map layout) / Spherical (per-vertex equirectangular lat-long from the
  camera, radius drives depth for occlusion; coarse geo distorts at the poles /
  ±180° seam). Projection is centralized in a buildProjectionForMode() helper
  used by all three matrix sites (main, motion-blur sub-sample, previous-frame
  velocity); UV/Spherical run in the kBeauty/kInstance vertex shaders via a
  u_projMode uniform (+ u_view/u_near/u_far for spherical). "Render Camera" mode
  was intentionally dropped — our cameras have no projection-type, so it would
  just equal Perspective.

- **3D viewport: geometry shaded with its connected material/texture (2026-06-13)** —
  Geometry in the 3D viewport was flat/grey unless wireframe was on. Now, when a
  geo has a material or image connected, the viewport previews it textured across
  every draw path — Card3D, Sphere3D, Cube3D, Cylinder3D and meshes
  (ReadGeo / ReadAlembicArchive). Per geo the texture is resolved from a connected
  **Material3D**, the geo's own image input, or a downstream **UVProject**'s
  projection plate (a new `findUVProjectForGeo` walk locates the UVProject so its
  projected UVs show in the viewport, not only in ScanlineRender). Material3D and
  UVProject each gained a `CachedTexture` + `updateCachedTexture()` to render the
  preview (Material3D from its Diffuse input, UVProject from its img input).
  Cached preview textures are scene-linear, so a new `uploadPreviewTextureSRGB()`
  converts them through an sRGB transform on upload — previously the 3D view drew
  raw linear and looked darker than the 2D viewer; now they match. Supports
  primitives, meshes, and common image formats including EXR.

- **3D viewport tabs persist across project save/load (2026-06-13)** —
  A 3D viewport (`viewport3d{N}`) placed in a split pane was lost on reload: the
  tab was never serialized the way histograms are, so the saved pane layout
  referenced a tab that didn't exist on load and its split was dropped. The tab
  script names are now saved in `ProjectGuiSerialization` (new class version 13,
  back-compatible load), and on load each viewport3d is recreated + registered
  *before* `restoreLayout()` — mirroring how viewer tabs survive `wipeLayout` — so
  the layout relocation drops each 3D viewport back into its saved split pane.
  Note: like all workspace restore, this only applies when the
  **"Load workspace embedded within projects"** preference is enabled (off by
  default — when off, no saved layout is restored at all; the save side was always
  correct).

- **Viewport3D survives GL context recreation + timeline frame sync fixed (2026-06-13)** —
  When a 3D viewport is reparented during a workspace/layout restore, Qt can
  recreate the `QOpenGLWidget`'s GL context and call `initializeGL()` again. The
  ImGui font texture and particle shader from the destroyed context were kept
  (guarded by `imguiInitialized`), so `paintGL` bound stale GL handles and crashed
  intermittently on an in-session File→Open (masked by NDEBUG in release builds).
  `initializeGL` now rebuilds the font texture and particle shader program on every
  context init, keeps the ImGui CPU-side context one-time, and guards the refresh
  `QTimer` so it isn't stacked on a second init. Same GL-lifetime class as the
  earlier viewer shader-context crash. Also fixed the timeline sync: the slot
  `onFrameChanged(double)` didn't match `TimeLine::frameChanged(SequenceTime,int)`,
  so the connect silently failed and scrubbing never updated the 3D viewport — the
  slot now matches the signal signature.

- **Cycles: Alembic archive sub-meshes render under the CyclesRenderPass object tables (2026-06-12)** —
  A `ReadAlembicArchive` emits one SceneNode per sub-mesh (named
  `<archiveNode>/<entry/path>`), but the CyclesRenderPass visibility / holdout
  tables key on each geo *node's* script name. So archive entries missed the table
  lookup, fell into the "not in any category" branch, and were set invisible — the
  archive was discovered but didn't render. Archive entries now map back to their
  archive node's script name for the visibility, holdout and reflection-matte
  lookups, so a whole archive inherits its node's row like any other geo.

- **DevStamp routing node — the Stamps wireless-connection tool (2026-06-12)** —
  - A transparent pass-through node for decluttering the graph (inspired by
    Adrian Pueyo's Stamps for Nuke). An **Anchor** taps a source node; **Stamps**
    placed anywhere reconnect to it with their input wire hidden (the node's
    "Hide inputs" knob), so long cross-graph pipes disappear.
  - Unlike a Dot it is a full `EffectInstance` — it has a settings panel, a label,
    the Hide-inputs knob, and `title` / `tags` / `role` knobs (which the Python
    driver sets). `isIdentity → input 0`, so 2D image streams pass through
    unchanged; 3D / Cycles / material / camera streams are carried by topology.
  - **Transparency**: `DotUtils.h` gains `isGraphPassthrough()` (Dot OR DevStamp),
    and `skipDots()` routes through it — so the ~26 typed-input sites that already
    call `skipDots` see through Stamps for free. The 3 explicit Dot-skip sites
    (`SceneGraph` geo chain, `CyclesPassRender` scene discovery, `ParticleModifier`
    force chain) use the helper too. So a Stamp is transparent everywhere a Dot is.
  - Driven by a pure-Python tool (`~/.Natron/stamps.py` + `initGui.py`, currently
    local user config): F8 contextual hotkey (anchor+stamp / another stamp /
    searchable Anchor panel), reconnect-by-title, amber Anchor / green Stamp tints.

- **ColorChartMatch: Normalize, reference-colorspace fix, Target corner-pin (2026-06-12)** —
  Brought to parity with Marco Meyer's mmColorTarget gizmo.
  - **Normalize** — pre-scales the source samples by the Rec.709 luminance ratio of
    the mid-grey patch (target/source) before the least-squares solve, so the match
    fixes chroma without changing the plate's exposure. Mid-grey patch 21 (15 for
    ColorChecker Passport Video); auto-disables itself if that patch is off.
  - **Reference-colorspace bug fixed** — the chart reference (linear sRGB) was only
    converted to the working colorspace inside `knobChanged`, which never fired
    because ACEScg is the default — so reference matching compared an ACEScg source
    against an sRGB target (gamut mismatch, worst in red, vs the Nuke gizmo). The
    patch defaults are now converted to the default colorspace at init.
  - **Target corner-pin** — an independent Target corner-pin (`tgtTo`) plus a
    Source / Target / Corrected view switch. A target chart framed differently from
    the source can now be positioned and sampled on its own corners (previously it
    reused the source corner-pin position). `render`/`getRegionOfDefinition` show the
    viewed input (target fetched via `getImage` with a source fallback, render-clone
    safe); the overlay + corner dragging follow the active view.

- **ReadAlembicArchive: world-space user transform + Rotation Pivot (2026-06-11)** —
  - **Bug.** On an archive with a unit scale baked into its embedded chain (e.g. an
    FBX→Maya export with a 100× cm→m conversion on the top node), translating the
    archive moved the geometry by 100× the knob value, so the viewport gizmo (drawn in
    knob space) disconnected from the geo, worsening linearly with distance from the
    pivot — *"matches at 0, drifts apart as you transform."* Root cause: the user T/R/S
    was applied as the archive **root parent** (innermost in the matrix chain), and the
    multiply convention scales a parent's *translation* by its child's scale.
  - **Fix.** The archive's user T/R/S is now applied in **WORLD space** — post-multiplied
    onto each entry's final world matrix in a dedicated pass (`archiveWorldXforms`) after
    `computeWorldTransforms`, rather than baked into the root's local matrix. Translation
    is added un-scaled (1:1 with the knob regardless of baked unit scale) and rotation/
    scale pivot around the geometry centre in world space. The gizmo, the drag-writeback,
    and the Cycles/viewport render all read this same world matrix, so they stay locked
    together. Scale-agnostic — 1× archives are unaffected (no regression).
  - **Rotation Pivot knob.** New "Rotation Pivot" choice on the Transform tab:
    **Bounding-Box Center** (default — gizmo on the geo, rotate in place; computed per
    rebuild from the archive's own geometry bounds), **Authored Origin** (the archive's
    top-transform origin — for archives with a meaningful root, e.g. a rigged character),
    **World Origin** (legacy pivot around 0,0,0). `SceneNode` gained a `pivot[3]` +
    `SceneGraph::buildTRSPivot`; the gizmo seeds at `translate + pivot` and backs the
    pivot out on writeback. Diagnosed live with a `NATRON_DEBUG_PIVOT` instrument
    (since stripped) that compared the gizmo pivot against the actual rendered bbox
    centre — confirmed the 100× via `abcechobounds` on the source archive.

- **CyclesRenderPass: render-pass disk output + RV / linked-Read review (2026-06-11)** —
  - **Render to Disk.** New Output tab on CyclesRenderPass: a **Render to Disk** button
    + **Start / End / Increment** frame range (auto-filled from the project range)
    writes the pass over the range to `<Output Path>/<Pass Name>/v###/<Pass Name>.####.exr`.
    Output Path is a new knob on **CyclesRenderSettings** (defaults to the project folder);
    a connected CyclesRenderPass inherits it and appends `<Pass Name>/v###/`. The version
    **auto-increments** per render (scan the pass folder for the next free `v###`). One
    multi-layer EXR per frame — Combined/beauty (RGBA) + every enabled AOV as named layers,
    16-bit half / ZIP. Reuses `prepareCyclesPasses`/`executeCyclesPasses` (full res, scene
    slot 0) → `CyclesRenderer::saveMultiLayerEXR`. Shows Natron's native progress bar
    (`AppInstance::progressStart/progressUpdate/progressEnd`) with a Cancel button; the
    range render blocks the UI but `progressUpdate` pumps the event loop so it stays
    responsive (Cancel is polled between frames).
  - **Open in RV** — launches RV / OpenRV on the latest version's sequence (RV Executable
    knob, falls back to `NATRON_RV_PATH`); mirrors the Read node's button.
  - **Import / Update Render + linked Read.** Import Render creates a Read reading the
    latest version, linked to the pass (its script name stored in a hidden persistent knob,
    so the link survives save/reload). Re-rendering does **not** auto-update the Read —
    instead it's flagged outdated: a warning badge on the Read node (persistent message)
    plus a status line on the pass (`OUTDATED v003 → v005`). **Update Render** re-points the
    linked Read to the latest version and clears the flag. This keeps a broken re-render
    from silently replacing a good version in comp — adoption is an explicit click.

- **Dot-input fixes + RenderPass → CyclesRenderPass rename + denoise tick (2026-06-10)** —
  - **Denoise tick (OpenImageDenoise, CPU).** New **Denoise** checkbox on the
    CyclesRenderPass Preview tab (and the previously-dead CyclesRender / CyclesRenderSettings
    Denoise knobs are now wired). `CyclesPassRequest::denoise` → `renderer.setDenoise()`
    → `scene->integrator->set_use_denoise()` with `DENOISER_OPENIMAGEDENOISE` /
    `denoise_use_gpu=false`. Cycles auto-adds the denoising albedo/normal aux passes;
    scene passes default to `PassMode::DENOISED`, so the output driver's "Combined"
    read returns the denoised result (auto-falling-back to noisy when off).
    Deployment gotcha (MSYS2): OIDN's core looks for `OpenImageDenoise_device_cpu.dll`
    but the package ships it `lib`-prefixed, so the CPU device fails to load
    ("unsupported device type: CPU") until an un-prefixed copy is placed next to the
    core / exe — see PACKAGING_NOTES.
  - **Typed inputs now see through Dot routing nodes.** Camera / render-settings /
    material / particle-stream / projection-geo inputs were resolved as
    `dynamic_cast<T*>(getInput(slot).get())`, which returns null when a Dot sits
    between source and consumer (a Dot is none of those types), so the input
    silently did nothing. Added a shared `Engine/Dev/DotUtils.h` → `skipDots()` and
    routed every typed-input resolution through it: CyclesRender / CyclesRenderPass /
    ScanlineRender / Project3D / UVProject / CyclesRenderPassManager / DeepToPoints
    (cameras), the CyclesRenderSettings inputs, the geo-node material inputs
    (Card3D / Cube3D / Cylinder3D / Sphere3D / ReadAlembicArchive / ReadGeo +
    GeoMaterialOverride), and the particle chain (Attribute / Emitter / Instance /
    Merge / Modifier incl. the force-chain walk / Solver / Spawn / WriteAlembic).
    Scene3D / Group3D / GeoMaterialOverride also skip Dots in their frame-varying
    (`getHasAnimation`) check so animated content behind a Dot still re-renders.
    Scene/holdout discovery (`collectSceneNodes`) already saw through Dots.
  - **RenderPass node renamed to CyclesRenderPass** (label, plugin ID, C++ class,
    files `CyclesRenderPass.{h,cpp}`) for consistency with the Cycles* family. Old
    plugin ID `fr.inria.built-in.RenderPass` is aliased in
    `AppManager::getPluginBinaryFromOldID`, so existing projects still load the node.

- **CyclesRenderPass: per-light ray visibility + reflection matte + combined light×color AOVs (2026-06-09)** —
  - **Per-light ray visibility** — the Lights controls moved onto the Objects page
    (behind a "Separate Passes" separator alongside Shadow Catchers / Reflection
    Matte). Each active light is a row `[Active] [Cam] [Refl] [Diff] [Trans]`; the
    four ray toggles drop that light — or the dome environment — from
    Camera/Reflection/Diffuse/Transmission rays per pass while it still lights the
    scene. Dome → `scene->background->set_visibility(mask)` (+ camera bit drives
    `set_transparent`); other lights → light-wrapper `ccl::Object->set_visibility`.
    Threaded CyclesRenderPass → `CyclesPassRequest::lightRayVis` → `CyclesRenderer`.
    Caveat: for non-dome lights the mask hides the light's visible SHAPE in that ray
    type, not its illumination (Cycles has no per-ray use_glossy/use_diffuse socket).
  - **Reflection Matte** — new object category. Flagged objects are re-rendered as
    pure white emitters in a SECOND `renderToBufferWithCameraMultiPass` pass
    (`_impl->emissiveMatteMode`, `createEmissiveMatteShader`) whose Combined is routed
    into a `ReflectionMatte` plane, so the matte reads both directly and in
    reflections. The original one-render shader-AOV plan was a DEAD END: Cycles'
    `svm_node_aov_check` (`kernel/svm/aov.h`) gates every `OutputAOVNode` write on the
    primary camera ray, so a shader AOV can never appear in a reflection — emission
    can. ~2× render time when enabled (only then).
  - **Combined Diffuse / Glossy / Transmission AOVs** — new toggles on CyclesRenderPass and
    CyclesRender. Synthesized post-render as `(Direct + Indirect) × Color` (the kernel
    only writes the direct/indirect/color sub-passes, never a category `PASS_GLOSSY`),
    so each lobe is viewable at beauty-matching levels instead of the blown-out raw
    HDR light pass. Sub-passes are auto-rendered and dropped if not requested on their
    own; one unified `combinedPlanes` loop drives all three.

- **Stability + playback fixes: viewer GL crashes, particle 3D-viewport playback, timeline drift, lighting (2026-06-08)** —
  - **Viewer GL crash fixes** — the viewer's shader programs are parented to the
    `QOpenGLContext`, so context recreation (splitting/docking/reparenting a viewer)
    left the owning `unique_ptr`s dangling, and viewer teardown freed GL resources
    with no current context → SIGSEGV in `Qt6OpenGL` (release builds compile out Qt's
    safety check, so it crashed instead of warning). Fixed: `initializeGL()` releases
    (not resets) the dangling programs and rebuilds on the live context; `~ViewerGL`
    makes the context current before destroying the Implementation.
  - **Particle 3D-viewport playback** — `getParticleData()` returned a deep copy on
    every call (concurrency-safety), but the 3D viewport calls it per repaint on the
    GUI thread, so playback copied all particles per frame on the main thread and
    stalled the player. It now returns the immutable cached snapshot directly on a
    cache hit (no copy). Also serialised `getParticleData()` against the paint/render
    data race, and added a non-blocking "Simulating particles…" banner on cold sims.
  - **Timeline click-drift + playback** — clicking a frame during slow renders could
    land 1-3 frames ahead because a user seek went through the playback-restart path;
    a user seek now clears playback-auto-restart so it renders a single frame, and the
    timeline-change handler no longer re-renders an actively-playing viewer.
  - **CyclesRenderPass lighting** — an empty Active-Lights selection now renders **no**
    lights (was: all); toggling any object/light checkbox invalidates the frame cache
    (`incrementKnobsAge`) so the change shows on every frame, not just after a scrub.

- **Colour management pass: native OCIO viewer + config-aware materials + pass output colourspace + CyclesRenderPass live preview (2026-06-07)** —
  - **Native OCIO-aware viewer** — the viewer colourspace dropdown now lists the
    active OCIO config's `Display / View` transforms (e.g. ACES Output Transforms)
    alongside the built-in Linear/sRGB/Rec.709/BT1886.
    - *Stage 1 (CPU, 8-bit path)* — `scaleToTexture8bits_generic` applies the OCIO
      display transform via `OIIO::ColorConfig` when a view is selected; the
      display/view is folded into the texture-cache key so switching is never stale.
    - *Stage 2 (GPU, 32-bit float path)* — `ViewerGL` builds a dedicated shader from
      OCIO's `GpuShaderDesc` (GLSL 1.2 + LUT textures) and applies the transform on
      the GPU, so ACES views are **real-time** (exposure/gamma/scrub with no
      re-render, full float precision). Falls back to the CPU/built-in path if the
      GPU shader can't be built. In 32-bit float mode the whole dropdown (built-in
      + OCIO) runs on the GPU; in 8-bit it all runs on the CPU.
  - **Config-aware Material3D colourspaces** — the diffuse/emission texture
    colourspace menus are populated from the active OCIO config (new header-only
    `Engine/OCIOColorSpaceUtils.h`) and return the entry id string, so names resolve
    under any config (fixes ACES, where plain "sRGB" is "sRGB - Texture" and was
    silently mis-decoding). Falls back to the legacy fixed list without OCIO.
  - **Per-pass output colourspace (disk renders)** — `CyclesRenderSettings` gains a
    default "Output Colorspace"; `CyclesRenderPassManager` adds a per-pass JSON
    `colorspace` override (per-pass → Settings → fallback). EXR is written
    scene-linear and tagged; PNG/JPG/TIFF are converted scene-linear → target so
    reviews display correctly (a scene-linear target auto-promotes to the config
    display space); data AOVs (depth/normal/position/vector/id/cryptomatte) are
    never converted. Fixes LDR pass output that was raw-linear-in-8-bit. The
    in-graph `CyclesRender` output deliberately stays scene-linear (use a Write node
    for EXR delivery in another space).
  - **CyclesRenderPass live Cycles preview + AOV tab** — `CyclesRenderPass` renders its own live
    Cycles preview reflecting that pass's visibility/holdout/shadow-catcher/light
    setup (new camera + settings inputs, Preview tab) via the shared
    `CyclesPassRender` helper (`prepareCyclesPasses` gained a `sceneInputSlot` param),
    plus an AOV Passes tab (multi-plane output mirroring `CyclesRender`). Wire
    scene+camera and connect to a Viewer — no separate `CyclesRender` needed.
  - **CyclesRenderPass scene-discovery fixes** — discovery now uses the renderer's
    recursive `collectSceneNodes` walk (via `enumerateSceneGeo`/`enumerateSceneLights`),
    so Dot routing nodes are seen through, lights nested in a Group3D are found, and
    container/decorator nodes (Scene3D/Group3D/GeoMaterialOverride) are no longer
    listed as renderable geo.
  - **ACES v4.0.0 chain consistency** — verified end-to-end: Read →
    scene_linear (ACEScg) → Cycles/comp → Viewer/Write, all reading the same `$OCIO`.
    `ColorChartMatch` already correct (config-independent colorimetric matrices,
    ACEScg default, AP0/AP1 primaries unchanged in ACES 2.0).

- **Per-geo material override + archive transform + viewport isolate + node/tree fixes (2026-06-06)** —
  - **GeoMaterialOverride ("Material Override") node** — assigns a different
    material to specific sub-objects of an upstream `ReadAlembicArchive` without
    duplicating geometry. Sits in the geo chain (`archive → Material Override →
    Scene`): input 0 = Geo (passed through), input 1 = Mat. The `surfaces` knob
    lists archive paths (matched exact / ancestor / bare-leaf-name, so the names
    shown in the tree work). A pure decorator — `SceneGraph::rebuild` pre-scans
    override nodes and tags each matching `SceneNode.materialNode` (new field);
    `collectSceneNodes` descends the override's Geo input so the archive behind it
    is still collected. `CyclesRenderer`'s per-node shader pick uses
    `sn.materialNode`; precedence is **downstream/per-pass override → per-part
    override → archive base material**. Disabling the node (`isNodeDisabled()`)
    bypasses the override (geo still flows). Chain several for several materials.
  - **Surface picker UI** — `Gui/MaterialOverridePickerWidget` (added to the node
    panel via `NodeSettingsPanel::initializeExtraGui`, mirroring the archive's
    tree) shows a checkable hierarchy read from the connected archive; ticking
    writes full paths into the `surfaces` knob — point-and-click instead of typing.
    Built without `Q_OBJECT` (lambda connections) so there's no moc to generate.
  - **Render-cache correctness** — `CyclesRender`'s scene hash now incorporates
    the per-part override (a flag + the override material's params, mirroring the
    renderer's precedence), so editing the Surfaces list or the override material
    busts the cache and re-renders (it was serving stale before).
  - **CyclesRender "Refresh Passes" button** (AOV tab) — clears the internal cache,
    re-runs metadata to re-publish the output planes, and forces the viewers to
    re-render, for when a toggled AOV doesn't propagate without scrubbing.
  - **AlembicTreeWidget re-entrancy crash fix** — unticking a surface wrote the
    `excludedPaths` knob, which synchronously reloaded the archive and emitted
    `archiveReloaded` → `refresh()` → `_tree->clear()`, freeing the clicked item
    *inside* its own `itemChanged` signal → use-after-free SIGSEGV in Qt's
    item-view (the long-standing "crash on scrub/untick"). Fixed with an
    `_applyingExcluded` guard so the self-induced reload skips the tree rebuild
    (the entry set is unchanged — only the visibility filter).
  - **ReadAlembicArchive user transform** — new "Transform" tab (Translate /
    Rotate / Scale X/Y/Z + a **Uniform Scale**), applied to the archive's root
    `SceneNode` in `SceneGraph::rebuild` so it propagates to every entry via the
    worldMatrix chain (scale/move the whole archive when its geo comes in at the
    wrong scale). Read by knob name → archives saved before this load at identity;
    animatable; composes with a parent Group3D. Works in viewport + Cycles for
    free (both read worldMatrix; the Cycles cache already hashes it).
  - **3D viewport "Isolate Selected"** — new second toolbar row in
    `Viewport3DTab` (room for future buttons) with an Isolate toggle. When on,
    `Viewport3D` draws only the selected node + its descendants (archive
    sub-entries are `selected/...`); nothing selected = no-op. Viewport-only
    (doesn't affect the Cycles render); grid stays visible.
  - **Read node no longer grows on scrub** — `NodeGui::adjustSizeToContent` now
    derives the width deterministically from content (icon + label, or preview)
    instead of feeding `boundingRect()` back in. `QGraphicsRectItem::boundingRect()`
    includes the pen-width margin, so the old feedback crept the node wider on
    every label change — and a Read node updates its sublabel to the current
    frame's filename every frame, so scrubbing ballooned it. Affects only
    sublabel-bearing nodes (Read/Write/Merge); they now size-to-fit stably.
  - Design + revert notes: `GEO_MATERIAL_OVERRIDE_DESIGN.md`.

- **Geo auto-load on project open + viewport / review QoL (2026-06-04)** —
  - **Geometry & Alembic nodes load on project open** — `ReadGeo`,
    `ReadAlembicArchive`, `ReadAlembicCamera`, and `ReadAlembicTransform` only
    read their file inside `knobChanged` (file-path change or a manual **Reload**
    click). Restoring a saved knob value on project load does **not** fire
    `knobChanged`, so the path was correct but the data was never read — every
    loaded scene needed a manual Reload on each geo node. Each node now overrides
    `onKnobsLoaded()` (Natron's post-deserialization hook, `Node.cpp`) and re-runs
    its existing load path on the restored file. For `ReadGeo` the `.obj`/`.abc`
    dispatch + `isLoading` guard + metadata refresh was pulled out of the
    `knobChanged` lambda into a shared `loadGeoFromFile()` that both paths call;
    `ReadAlembicArchive` also refreshes metadata (so animation flags reach the
    cache). Empty paths stay a no-op, matching the existing `knobChanged` guards.
  - **Backdrop renders as a flat color** — `NodeGraphRectItem` painted a subtle
    top-to-bottom gradient over every node's base color, so a Backdrop's picked
    color read differently from what was chosen. Added an opt-in flat mode
    (`NodeGraphRectItem::setFlat`); `NodeGui::createGui` enables it for backdrops
    only. Regular nodes keep their gradient; a Backdrop now shows the picked color
    exactly, Nuke-style.
  - **Read "Open in RV" button** — mirrors the Write node's RV integration on the
    Read node: an "RV Executable" file knob (pre-filled from `NATRON_RV_PATH`) +
    an "Open in RV" button that launches RV/OpenRV detached on the Read node's
    source pattern (RV parses `####`/`%04d` natively). Falls back to the env var at
    click time and reports a persistent message when the exe path or source file
    is missing. Fast input review without spinning up a viewer.

- **Lighting / scene-traversal fixes + CyclesRender holdout input + Material3D transmission map (2026-06-03)** —
  - **Light rotation in viewport** — `SceneGraph::rebuild`'s Light3D branch was
    calling `buildTRS(..., 0,0,0, ...)`, discarding the `rotateX/Y/Z` knobs, so
    the viewport drew every light un-rotated (most visible on Spot/Area). Now
    reads the rotation knobs like the geometry path. (The Cycles render already
    rotated lights via `buildLightTransform`; this was a viewport-only gap.)
  - **Lights use the SceneGraph world matrix** — the render light loop now sets
    `obj->set_tfm(natronMatrixToCyclesTransform(sn.worldMatrix))` (like geometry)
    instead of rebuilding from local knobs, so grouped/nested lights follow the
    parent Group3D transform and the render matches the viewport. Byte-identical
    for ungrouped lights (`buildTRS` ≡ `buildLightTransform`). `buildLightTransform`
    + its 2 matrix helpers are now dead code (kept; harmless).
  - **Recursive scene-node collection** — `prepareCyclesPasses` /
    `enumerateScene{Lights,Geo}` walked containers only one level deep, so
    `Lights → Group3D → Scene3D → render` never collected the grouped lights/geo.
    New `collectSceneNodes()` descends through every nested Scene3D/Group3D.
  - **Dot pass-through** — scene traversal now sees through `Dot` routing nodes
    (`skipDots()` + Dot handling in `collectSceneNodes`), so geo/lights behind a
    Dot on any input (scene, holdout, CyclesRenderPass) pass through.
  - **CyclesRender "holdout" input (slot 4)** — geo wired here is added to the
    scene AND flagged `set_use_holdout(true)`, punching a transparent matte of
    its shape. Additive (independent of any CyclesRenderPass visMap). Threaded as
    `CyclesPassPrepared::holdoutNames` → `renderToBufferWithCameraMultiPass` /
    `syncSceneWithCamera` (new `holdoutObjects` param). Covers the primitive geo
    loop (Sphere/Card/Cube/Quad); ReadGeo/particles/volumes not yet wired.
  - **Material3D transmission map** — new input 5 "Transmission" + "Transmission
    Map" file knob, baked like the other maps and wired to the Principled
    "Transmission Weight" socket. Glass was already supported via the scalar
    Transmission + IOR knobs (→ `set_transmission_weight` / `set_ior`); this adds
    per-pixel masking. IOR remains scalar-only. (Transmission bounces default 8,
    on CyclesRenderSettings + CyclesRender — bump for thick/stacked glass.)

- **Cycles shadow catcher — working comp pass + the lamp-exclusion fix (2026-05-31)** —
  Shadow catcher (invisible card catches a sphere's shadow into alpha, for comp)
  now works, via the **CyclesRenderPass** node (interactive) and the
  **CyclesRenderPassManager** batch path. Two fixes: (1) the matte output was
  flattened onto a white backdrop with alpha=1 — now output directly as a
  premultiplied comp pass (RGB = objects, ALPHA = shadow density + coverage,
  transparent elsewhere); (2) **the lamp's wrapper object must be
  `set_is_shadow_catcher(true)`** — otherwise Cycles stamps
  `SHADER_EXCLUDE_SHADOW_CATCHER` on it (`scene/light.cpp:331`), the lamp is
  skipped in the catcher's unshadowed reference pass, `color_catcher=0`, and the
  shadow ratio collapses to a flat 1.0. Direct-light shadows DO work with a
  black world; no environment needed. `[Cycles SC]` diagnostics are gated behind
  env `NATRON_DEBUG_SC`. The CyclesRenderPass "everything-starts-excluded" model means
  you must mark the caster (Camera/Trace) as well as the catcher.

- **CyclesRenderPassManager — custom pass-table UI + live preview (2026-05-31→06-02)** —
  The "Passes (JSON)" text box is replaced by a custom spreadsheet **table
  widget** (`KnobPassTable` / `Gui/KnobGuiPassTable` / `Gui/PassTableWidget`,
  registered in both knob factories; backing store stays the same JSON string so
  save/load/undo are unchanged). Increments: table (Name/Type/On/Samples/AOVs/
  File + Add/Remove) → readability styling → per-pass "Selected Pass" detail
  panel → discovered-name **dropdown pickers** for object/light scoping + a
  "Refresh Objects" button (new `discoverSceneObjects()`) → **AOV checkbox** grid
  (custom/token AOVs preserved) → live **multi-plane preview**: "Preview Selected"
  renders the chosen pass to a connected Viewer with each ticked AOV as a Viewer
  layer (`render()` rewritten from a transparent-black sink; secret
  `previewPassIndex`; node made `isMultiPlanar()` + `getComponentsNeededAndProduced`).

- **CyclesRenderPassManager — material override + shadow catcher / holdout / phantom promotion (2026-05-30)** —
  closes the gap with the CyclesRenderPass node's full visibility model. Four
  new JSON fields per pass:
  - `materialOverride` (script name) — Blender-style material override:
    every mesh in the batch renders with this MaterialProvider's shader
    instead of its own. Standard clay-render / shadow-pass pattern.
    Particles + volumes keep their own shaders. Unresolvable name
    aborts the batch with a stderr error (same pattern as
    cameraOverride).
  - `shadowCatcherObjects` / `holdoutObjects` / `traceObjects` —
    semicolon-separated script names of scene geo that should be
    promoted from default-visible to a specific visibility profile.
    Shadow catcher catches shadows while being invisible to camera;
    holdout punches the alpha (clean-plate); trace contributes to
    reflections / refractions / shadows but is invisible to camera
    (phantom). Promotion priority: excluded > shadow catcher >
    holdout > trace > default. The standard shadow pass is
    `shadowCatcherObjects = "Ground"; traceObjects = "Hero"; materialOverride = "WhiteDiffuse"`.

  Implementation: `CyclesRenderer::renderToBufferWithCameraMultiPass`
  + `syncSceneWithCamera` gain a `MaterialProvider* materialOverride`
  parameter; the per-mesh `createMaterialShader` call site substitutes
  the override when present. `CyclesPassRequest::materialOverride`
  threads through `executeCyclesPasses`. The manager's per-batch
  visMap construction expands: when ANY of object scoping / SC / HO /
  TR is set, build a full map covering every scene object with the
  computed profile per the priority table. Batch key extends with
  `|mat=|sc=|ho=|tr=` segments so promotions / overrides force
  separate Cycles sessions. New `enumerateProjectMaterials` diagnostic
  prints every `Material3D` node so users can match what to put in
  `materialOverride`.

  Shadow-catcher output today: the shadow contribution is baked into
  the `Combined` pass via Cycles' `use_approximate_shadow_catcher`
  mode. Catcher-flagged objects appear in `Combined` darkened by the
  shadow factor, multiplied by their (override or own) surface color.
  Exposing the dedicated `PASS_SHADOW_CATCHER` trio
  (raw accumulator + sample count + matte) as a separate AOV is
  deferred — Cycles' pass accessor for that pass does an internal
  divide-by-Combined that bottoms out at 1.0 when the catcher
  accumulator isn't populated, so it needs all three passes wired up
  together plus a documented comp formula. See TODO.
- **CyclesPassRender — prepare/execute split, 5A.2 dedup landed (2026-05-30)** —
  collapses the scene-build / Material3D bake / Cycles invocation
  duplication between `CyclesRender::render()` and the shared helper.
  `renderCyclesPassesForEffect()` is now a thin wrapper around two new
  primitives: `prepareCyclesPasses()` (walks obj input → optional
  CyclesRenderPass → Scene3D/Group3D, builds the scene graph, bakes materials,
  resolves the camera) and `executeCyclesPasses()` (invokes Cycles with
  a caller-owned `CyclesRenderer&`). The new `CyclesPassPrepared` struct
  exposes the resolved sceneGraph, camera params, and CyclesRenderPass pointer
  so callers can inspect/hash before deciding to execute.
  `CyclesRender::render()` now does `prepare → hash → cache check →
  execute`, swapping out ~70 lines of duplicated scene-build + Cycles
  call code. The cache hash is bit-for-bit identical (the hash block
  reads `sceneGraph` / `renderPass` via local aliases bound to
  `prepared`), so existing render behavior is preserved.
  CyclesRenderPassManager keeps calling the wrapper unchanged.
- **CyclesRenderSettings — shared settings node + wiring (2026-05-30)** —
  splits sampling / integrator / DOF / motion-blur knobs out of CyclesRender
  into a dedicated `CyclesRenderSettings` sink node. Both `CyclesRender`
  and `CyclesRenderPassManager` gain a new optional input slot 3 ("settings");
  when wired, the consumer `dynamic_cast`s the input effect to
  `const CyclesRenderSettings*` and pulls values per-frame. (Originally
  scoped with a `CyclesSettingsProvider` abstract interface in the
  CameraProvider/MaterialProvider style, but Qt6's AUTOMOC silently
  rejected Q_OBJECT under multi-inheritance with a non-QObject second
  base — fall back to duck typing on the concrete class for now.) Default values on the Settings node
  exactly mirror CyclesRender's existing knob defaults (samples=6,
  maxBounces=8, diffuse/glossy=4, transmission=8, DOF off, MB off,
  shutterTime=0.5, shutterPosition=Center) so a freshly-created Settings
  node connected to a CyclesRender produces identical output to the
  standalone path.

  On CyclesRender, connecting a Settings node hides the Render / Integrator
  / DOF / Motion Blur knobs via `setSecret(true)` from a new `onInputChanged`
  handler so users can't accidentally edit values that aren't being read.
  Output / AOV / Focus-helper / EXR knobs stay visible (those are
  CyclesRender-only concerns, not shared settings). DOF apertureSize is
  still derived from the active camera's focal length + F-Stop since
  that's a lens property, not a render setting. As a side effect of moving
  integrator resolution above the cache hash, a latent bug is fixed:
  changing bounce knobs now invalidates the cache and triggers a re-render
  (previously they were resolved inside the cache-miss branch and so never
  participated in the hash).

  On CyclesRenderPassManager, the provider applies uniformly to every batch
  in every frame: per-pass JSON `samples` still wins over the provider for
  that pass, but DOF / Motion Blur / Integrator come from the provider when
  connected (PassManager has no local knobs for those). When the Settings
  input isn't connected the renderer falls back to its own defaults (today's
  behavior). The Render-to-Disk stderr dump now includes a "Settings input"
  line saying whether the provider was found.
- **CyclesRenderPassManager — light-group / object / camera scoping + non-EXR output (2026-05-30)** —
  rounds out the per-pass control surface. Four upgrades to the JSON spec
  and one to the OIIO writer:
  1. **`@all_light_groups` magic AOV token** — drops the misleading
     separate-file light-group example in favor of the production
     workflow: beauty carries every light group as layers so comp can
     relight by mixing them. Set a Light3D's `Light Group` knob (e.g.
     `keyLight`), add `"@all_light_groups"` to a pass's `aovs`, and the
     manager expands it at render time to one `Combined_<group>` per
     unique non-empty group found in the scene. Explicit
     `Combined_<group>` entries are still allowed; the expander
     deduplicates.
  2. **Per-pass object scoping** — new `candidateObjects` /
     `excludeObjects` / `soloObject` fields parallel to the light
     scoping. `enumerateSceneGeo` walks the same input-1 → optional
     CyclesRenderPass → Scene3D/Group3D traversal as `enumerateSceneLights`
     and collects every non-Light3D node. `resolveActiveObjects` honors
     solo > candidates > "all minus excludes". When scoped, a full
     `ObjectVisibility` map covering every scene object is built
     (visible → `rayVisibility = 0x7FF`, scoped-out → `isExcluded =
     true`) and routed through `CyclesPassRequest::visMap`. Unscoped
     batches still pass `nullptr` so the renderer skips the
     per-object visibility code path entirely.
  3. **Per-pass camera override** — new `cameraOverride` field takes
     the fully-qualified script name of any `CameraProvider`-derived
     node in the project (Camera3D / ReadAlembicCamera / …). The
     manager resolves it via `getApp()->getNodeByFullySpecifiedName` +
     `dynamic_cast<CameraProvider*>` and routes it through a new
     `CyclesPassRequest::cameraOverride` pointer that the shared
     helper consults before falling back to input slot 2. Empty →
     input-2 fallback; non-empty-but-unresolvable → batch aborts with
     a clear stderr line rather than silently rendering the wrong
     angle. `enumerateProjectCameras` recurses the project tree and
     dumps every candidate name so the user can match what to type.
  4. **PNG / TIFF / JPEG output** — `CyclesRenderer::saveSingleImage`
     joins `saveMultiLayerEXR`. Dispatches on extension; per-pass
     `bitDepth` / `compression` strings are reinterpreted per format
     (PNG 8/16-bit, TIFF 8/16/32-bit + ZIP/LZW/None, JPEG 8-bit RGB
     with quality 1-100). Beauty `Combined` writes RGBA in non-JPEG
     formats; other AOVs write RGB so depth/AO scalar-broadcast AOVs
     don't end up with alpha=0. The manager's per-pass save loop
     dispatches by extension on `resolvedPaths[idx]`: `.exr` → existing
     multi-layer path; other formats loop over the spec's AOVs and
     inject `_<AOVName>` before the extension on multi-AOV passes so
     the per-AOV files don't overwrite each other. Single-AOV passes
     write to the path as-is.

  Batching key now covers `samples + active-lights + visible-objects +
  camera-override` so each scoping config gets its own Cycles session
  while still allowing identical scopings to share. Default seed JSON
  shrinks to two passes (`beauty_main` + `data_utility`); the
  formerly-disabled `lg_key_example` is gone now that
  `@all_light_groups` is the canonical pattern.
- **CyclesRenderPassManager — real Cycles output + batching + frame range + per-pass output (2026-05-29)** —
  graduates the Manager from the synthetic stub MVP to a usable disk
  renderer. New `Engine/Dev/Cycles/CyclesPassRender.{h,cpp}` exposes
  `renderCyclesPassesForEffect(effect, request, outBuffers, errOut)`
  which builds the scene graph from input 1 (walking through optional
  `CyclesRenderPass`, then `Scene3D`/`Group3D` containers), bakes Material3D
  textures, pulls camera params from input 2, and calls
  `CyclesRenderer::renderToBufferWithCameraMultiPass`. Logic duplicates
  the corresponding block in `CyclesRender::render()` for now; the
  cleanup pass (5A.2) will rewire CyclesRender to also call the helper
  and delete the duplicate. The Manager's Render to Disk path: parse
  JSON → filter active set → loop frame range → per frame group active
  passes into batches keyed on shared scene state (currently `samples`)
  → render union of AOVs per batch → demux per-pass and save EXR with
  the pass's own bit-depth + compression. Frame Mode knob picks
  Current / Range / Range No Re-render (the last skips frames whose
  output files already exist — for fast resume). Output resolution
  auto-detected from `app->getProject()->getProjectDefaultFormat()`.
  `CyclesRenderer::saveMultiLayerEXR` gets a new 5-arg overload taking
  `ExrOutputOptions { bitDepth, compression }`; the existing 3-arg form
  still exists for backward compatibility with the manual EXR button on
  CyclesRender.
- **CyclesRenderPassManager — sink node MVP 1-5C (2026-05-29)** — new node
  in `Engine/Dev/Cycles/CyclesRenderPassManager.{cpp,h}`. Owns a
  JSON-backed list of pass specs (multi-line `KnobString`, persisted in
  project files via normal knob serialization). "Render to Disk" button
  parses the JSON, filters the active set by the data.js semantics
  (`enabled && output && !mute && (!soloActive || solo)`), resolves
  dollar-token paths (`$PASS` / `$SHOT` / `$RENDER` from env, frame
  pattern via the same `####` / `%04d` / digit-group logic
  CyclesRenderer already has at `:500-540`), and writes synthetic
  multi-layer EXRs at the resolved paths as proof-of-life for the
  full pipeline. Real Cycles invocation comes in step 5A (refactor
  `CyclesRender::render()` so its scene-state setup + multi-pass call
  can be shared with the Manager). Architecture sketch:
  `RENDER_PASS_MANAGER_DESIGN.md` (local-only).
- **CyclesRender — Mist AOV + display fix for single-value passes (2026-05-29)** —
  added `PASS_MIST` via the standard 5-step add-pass recipe (knob → enabled
  list → plane → standardPasses[] → broadcast). While shipping it caught a
  long-standing display trap: 1-channel "A" planes (Depth / AO) render
  black in the viewer's default RGB display mode because R/G/B are
  undefined. Switched all three single-value AOVs (Depth / AO / Mist) to
  3-channel R/G/B planes with the scalar broadcast in the per-pixel blit
  block. Trap captured in `feedback_natron_single_channel_plane_display.md`
  and the recipe in `reference_cycles_add_pass_recipe.md`.
- **SphericalTransform Faces format (2026-05-29)** — adds 6 per-face cubemap
  inputs (`-Z, +Z, -X, +X, -Y, +Y` canonical order) so HDRIs can be split
  into individual face streams, edited per face, and recombined via a
  second SphericalTransform with `Input Format = Faces`. Each output pixel
  resolves its 3D direction, picks the matching cube face, and samples
  the corresponding input. Missing faces render black. Also surfaces a
  Natron-engine gotcha (`isInputOptional` must be true for slots that
  can legitimately be empty, else `checkTreeCanRender_internal` bails
  before any RoD/render call) — captured in
  `feedback_natron_input_optional_required.md`.
- **Scene-wide motion blur + GLSL closeout (2026-05-28)** — ScanlineRender
  gains a scene-wide multi-sample motion-blur pass (Centered / Start / End /
  Custom shutter offset, temporal jitter) covering camera, geometry,
  particles, and geo instances. Animated Alembic archive paths gain
  sub-frame interpolation for both xform and vertex animation; ReadGeo
  gains the same sub-frame interp. CyclesRender wires
  `ATTR_STD_MOTION_VERTEX_POSITION` for Alembic archive meshes (vertex
  motion blur). The last two legacy fixed-function holdouts inside
  ScanlineRender (volume ray-march + ParticleInstance immediate-mode draw)
  are migrated to GLSL 3.30 core; ParticleInstance now participates in
  MRT (Normal / UV / Pref / Velocity AOVs). ReadVDB's dense 3D texture
  switches from a cubic 64³ to non-cubic `resX/resY/resZ` preserving the
  VDB voxel aspect. ReadGeo + ReadAlembicArchive paths populate per-vertex
  normals so the Normal AOV no longer renders white on file-loaded meshes.
  3D viewport's `F` (Frame Selected) shortcut now also works when looking
  through an editable Camera3D — the camera node's translate is rewritten
  so the framed target sits at framing distance along the camera's view
  direction, preserving its rotation.
- **Phase 3 (2026-05-22)** — ScanlineRender migrated from fixed-function GL to a
  GLSL 3.3 + MRT pipeline. Adds 6 per-pixel AOVs (Depth / WorldPos / Normal /
  UV / Pref / Velocity) for both meshes and particles.
- **Phase 3E (2026-05-23)** — Retired the legacy fixed-function path entirely
  (particles + meshes all GLSL). Added Shading Mode knob (Shaded / Flat /
  Wireframe) and 3D viewport lighting modes.
- **Particle system Phase 2 (2026-04-07)** — 13 particle nodes, refactored
  solver architecture, geo collisions, motion blur (stretch cheat + multi-sample),
  instancing.

---

## Node Inventory

> Detailed one-line descriptions live in [`NODE_REGISTRY.md`](NODE_REGISTRY.md);
> this is a counts-and-categories summary. All registered in
> `Engine/AppManager.cpp` via `registerBuiltInPlugin<>()`.

### 3D Geometry (8 nodes)
| Node | Plugin ID | Description |
|------|-----------|-------------|
| **Sphere3D** | `fr.inria.built-in.Sphere3D` | Tessellated sphere with equirectangular UVs |
| **Card3D** | `fr.inria.built-in.Card3D` | Flat textured quad, aspect from image |
| **Cube3D** | `fr.inria.built-in.Cube3D` | 24-vertex cube with per-face UVs |
| **Cylinder3D** | `fr.inria.built-in.Cylinder3D` | Tessellated cylinder with caps |
| **ReadGeo** | `fr.inria.built-in.ReadGeo` | Single-mesh `.abc` / `.obj` loader |
| **ReadAlembicArchive** | `fr.inria.built-in.ReadAlembicArchive` | Multi-mesh Alembic archive (full hierarchy) |
| **ReadVDB** | `fr.inria.built-in.ReadVDB` | OpenVDB volume loader (Cycles PrincipledVolume + FastVolumeRender GPU source); soft fire/smoke splat viewport preview (`viewportDisplayRes`) |
| **Group3D** | `fr.inria.built-in.Group3D` | Groups 3D objects with unified transform |

### 3D Scene & Render (7 nodes — FastVolumeRender gated `NATRON_FASTVOLUME`)
| Node | Plugin ID | Description |
|------|-----------|-------------|
| **Scene3D** | `fr.inria.built-in.Scene3D` | Aggregates 3D objects for rendering |
| **CyclesRenderPass** | `fr.inria.built-in.RenderPass` | Multi-pass filter: visibility, holdout, shadow catcher, light selection |
| **ScanlineRender** | `fr.inria.built-in.ScanlineRender` | GLSL 3.3 + MRT rasterizer; 6 AOVs; Shading modes; particle render; projects Project3D materials; bg-input res/format conform |
| **CyclesRender** | `fr.inria.built-in.CyclesRender` | Cycles path tracer (NATRON_CYCLES); 12 AOVs |
| **FastVolumeRender** | `fr.inria.built-in.FastVolumeRender` | Real-time GPU VDB volume renderer (wgpu-native compute ray-marcher); gated `NATRON_FASTVOLUME` — see NODE_REGISTRY |
| **Project3D** | `fr.inria.built-in.Project3D` | Re-enabled 2026-06-17 (b1d83b512) as a camera-projection **material shader** (Nuke parity) — projected by ScanlineRender onto a geo's mat input |
| **UVProject** | `fr.inria.built-in.UVProject` | Rewrite mesh UVs (6 projection modes incl. STW perspective) |

### Camera & Lighting (4 nodes)
| Node | Plugin ID | Description |
|------|-----------|-------------|
| **Camera3D** | `fr.inria.built-in.Camera3D` | Camera with T/R, focal length, aperture, DOF |
| **ReadAlembicCamera** | `fr.inria.built-in.ReadAlembicCamera` | Import animated camera from `.abc` |
| **ReadAlembicTransform** | `fr.inria.built-in.ReadAlembicTransform` | Import animated transform/null/locator from `.abc` |
| **Light3D** | `fr.inria.built-in.Light3D` | Point/Spot/Area/Distant/Dome light with HDRI |

### Materials (2 nodes)
| Node | Plugin ID | Description |
|------|-----------|-------------|
| **Material3D** | `fr.inria.built-in.Material3D` | Standalone PBR material with texture map inputs |
| **Volume3D** | `fr.inria.built-in.Volume3D` | Procedural cloud volume — Sphere/Box + Enable-Noise (warp/coverage/erosion/edge-detail/seed/wind), vertical profile (base/top flatness, height falloff), presets; renders via FastVolumeRender (GPU) / ScanlineRender / Cycles |

### Deep Compositing — registered (17 nodes)
DeepRead, DeepWrite, DeepFlatten, DeepMerge, DeepRecolor, DeepSlice, DeepHoldout,
DeepFromImage, DeepGrade, DeepReformat, DeepCrop, DeepToPoints, DeepTransform,
DeepExpression, DeepColorCorrect, DeepDefocus, Blast.

Tier 3 (19 more) exists in code but is unregistered pending further testing —
see `NODE_REGISTRY.md`.

### Particles (16 nodes, "Phase 2 complete")
ParticleEmitter, ParticleGravity, ParticleDrag, ParticleTurbulence,
ParticleTurbulence2D, ParticleWind, ParticleKillBox, ParticleAttract,
ParticleVortex, ParticleSpawn, ParticleSolver, ParticleInstance, ParticleMerge,
WriteAlembicParticles, ReadAlembicParticles, ParticleAttribute.

### Channel (1 node)
DevShuffle.

---

## Source Layout

All 3D-system code lives under `Engine/Dev/` + `Gui/` on `RB-2.6`. Authoritative
file inventory is `git ls-files Engine/Dev/ Gui/Dev*` — counts shift as work
lands. Categories:

| Path | Contains |
|------|----------|
| `Engine/Dev/Scene3D/` | 3D geometry nodes (Sphere/Card/Cube/Cyl), readers (ReadGeo, ReadAlembic*, ReadVDB), scene + camera + light + material providers, ScanlineRender, UVProject, Project3D |
| `Engine/Dev/Cycles/` | CyclesRender Natron node + CyclesRenderer API bridge (gated by `NATRON_CYCLES`) |
| `Engine/Dev/Deep/` | All Deep* nodes + PointCloudData + DeepUtils |
| `Engine/Dev/Particles/` | Particle solver + emitter + 11 modifier/instancer/spawn nodes + shared ParticleData header |
| `Gui/Viewport3D.{h,cpp}` | ImGuizmo-based 3D viewport (camera orbit, gizmos, shading modes, look-through camera, axis grid) |
| `Gui/Viewport3DTab.{h,cpp}` | Panel wrapper (toolbar + viewport + timeline integration) |
| `Gui/ShuffleWidget.{h,cpp}` + `KnobGuiShuffle.{h,cpp}` | DevShuffle UI |
| `Gui/ImGuizmo/` | ImGui + ImGuizmo vendored (MIT licensed) |
| `tools/glsl_mrt_testbed/` | Opt-in standalone GLSL 3.3 + MRT feasibility tester (`BUILD_GLSL_TESTBED=ON`) |

Build wiring lives in the top-level `CMakeLists.txt` (Qt6 toggle,
`NATRON_CYCLES`, `BUILD_GLSL_TESTBED`) and each subdir's `CMakeLists.txt`
(source globs + per-target deps).

---

## Key Interfaces

### MaterialProvider (Engine/Dev/Scene3D/MaterialProvider.h)

Abstract interface implemented by all geometry nodes + Material3D:

```cpp
class MaterialProvider {
    virtual void getMaterialBaseColor(double time, double& r, double& g, double& b) const = 0;
    virtual double getMaterialRoughness(double time) const = 0;
    virtual double getMaterialMetallic(double time) const = 0;
    virtual double getMaterialSpecular(double time) const = 0;
    virtual void getMaterialEmission(double time, double& r, double& g, double& b, double& strength) const = 0;
    virtual double getMaterialTransmission(double time) const = 0;
    virtual double getMaterialIOR(double time) const = 0;
    virtual std::string getMaterialTextureFile() const = 0;

    // PBR texture map slots
    virtual std::string getMaterialNormalMapFile() const;
    virtual std::string getMaterialRoughnessMapFile() const;
    virtual std::string getMaterialMetallicMapFile() const;
    virtual std::string getMaterialEmissionMapFile() const;
    virtual double getMaterialNormalStrength(double time) const;

    virtual bool hasMaterialInput() const;
    virtual MaterialProvider* getConnectedMaterial() const;
};
```

### CameraProvider (Engine/Dev/Scene3D/CameraProvider.h)

Abstract interface implemented by Camera3DNode + ReadAlembicCamera:

```cpp
class CameraProvider {
    virtual void getCameraPosition(double time, double& tx, double& ty, double& tz,
                                   double& rx, double& ry, double& rz) const = 0;
    virtual double getFocalLength(double time) const = 0;
    virtual double getHAperture(double time) const = 0;
};
```

---

## Architecture Decisions

### Matrix Convention
ALL matrices are **column-major** (OpenGL convention). ImGuizmo's demo math functions (LookAt, Perspective, Cross, Dot, Normalize) are used verbatim throughout Viewport3D to prevent convention mismatches.

### Cycles Integration
- **Hybrid approach**: Raw GL viewport for interactive work + Cycles path tracer for final renders
- **CPU-only first**: Embree for BVH acceleration, OIDN for denoising
- **Camera convention**: Cycles looks +Z (not -Z like OpenGL) — forward column negated in camera matrix
- **Light convention**: Cycles lights emit along -column2 of Object transform

### Viewport (Viewport3D)
Replaced the original hand-rolled 3D viewport with this ImGuizmo-based rewrite:
- Spherical camera (camYAngle, camXAngle, camDistance) → LookAt matrix
- ImGuizmo::Manipulate for translate/rotate/scale gizmos
- ImGuizmo::DecomposeMatrixToComponents/RecomposeMatrixFromComponents for T/R/S ↔ matrix
- Navigation bindings from Preferences > 3D Viewport (`classifyNav`): Maya/Nuke default, Blender, legacy
- W/E/R keys for gizmo mode, F for frame selected

### ReadGeo (Alembic)
- Uses `reinterpret_cast<const float*>` for raw Alembic data access (avoids Imath struct layout crashes)
- `getTop().getName()` returns "ABC" — path navigation skips root name
- UVs via `getExpanded()` on `IV2fGeomParam` — gives per-face-vertex UVs matching faceIndices order
- Fan triangulation for n-gon faces when passing to Cycles

### Cache System
- Natron's ImageKey cache ignores time for "non-animated" nodes
- CyclesRender uses a hidden animated knob + `setIsFrameVarying(true)` to force per-frame cache invalidation
- Scene hash built from ALL camera, light, geometry, and material parameters
- **ParticleSolver frame cache (Phase A skeleton + Phase B wired-in, landed 2026-05-27)** — multi-frame in-RAM cache on each `ParticleSolver` instance, keyed by frame number. Stored in `ParticleSolverPrivate` as `std::map<int, CachedFrame>` (where each entry carries a deep-copied `ParticleDataPtr` + per-frame `knownIDs`) + `std::mutex` + `frameCacheHash` (U64 sentinel) + `frameCacheBytes` (memory accounting). New "Cache" page on the node: Cache Simulation / Max Cache (MB) / read-only Cached Frames + Cache RAM labels / Clear Cache button. `getParticleData()` consults the cache: hash mismatch → wipe and resim; exact-frame hit → restore + skip integration; miss → resume from nearest cached frame ≤ endFrame via `upper_bound`, integrate forward, cache each frame as it goes. Hash combines `input0->getHash()`, `input1->getHash()`, and the solver's own knob values. Debug coloring (showCollisions tint) is applied after cache reads, so the cache stores uncolored state. **No LRU eviction yet** — Phase C adds the actual cap-and-evict on `Max Cache (MB)`.

### Undo
- Natron has TWO undo stacks: per-node and global (NodeGraph)
- Gizmo transforms push `GizmoTransformUndoCommand` to NodeGraph's global stack for Ctrl+Z

---

## ScanlineRender GLSL/MRT Pipeline (Phase 3 + 3E)

The legacy fixed-function rasterizer (`glBegin` / `glEnd` / fixed-function
texture pipeline) was retired in 2026-05-22 → 2026-05-23. Current path:

- **Shaders** — `kBeautyVert` / `kBeautyFrag` for meshes, `kParticleVert` /
  `kParticleFrag` for particles. Volume rendering still uses its own shader
  pair under `Engine/Dev/Scene3D/ScanlineRender.cpp` (volume migration is
  deferred; volumes rely on fixed-function `gl_ModelViewProjectionMatrix`).
- **Geometry path** — interleaved VAO/VBO (15 floats: pos / uv / stw / normal /
  prevPos) + IBO + uniform-driven MVP. `renderGeoObjectGlsl` runs once per
  GeoData per motion-blur sample.
- **Particle path** — per-mode CPU-side accumulator into a single VBO
  (18 floats: pos / color / normal / uv / pref / velocity), drawn as
  GL_POINTS / GL_LINES / GL_TRIANGLES depending on mode. AOV uniform gates
  mirror the mesh shader.
- **STW projective texturing** — UVProject's Perspective mode emits 3-component
  (s, t, w) attribs. Shader detects via `u_hasTexture == 2` and does the
  perspective divide in-fragment (`v_stw.xy / v_stw.w`).
- **MSAA** — 4x via multisampled FBO + blit-to-resolve. AOV attachments share
  the same MSAA count.

### Multi-pass Output: 6 AOVs

Declared on plane -1 via `isMultiPlanar() = true` + `getComponentsNeededAndProduced`.
Allocated lazily — only enabled AOVs get MRT attachments.

| AOV | Source | Notes |
|-----|--------|-------|
| `depth.Z` | GL depth attachment (last sample) | Linear camera-space distance. Bg = camFar. |
| `world_position.xyz` | Reconstructed via `inverse(proj * view)` × NDC | Same depth caveat — single-sample. |
| `Normal.xyz` | Fragment shader from world normal | Normalized in-shader. |
| `uv.uvw` | Per-vertex UVs | Particles emit (0,0) except Sprite static. |
| `Pref.xyz` | Object-space position (= in_pos for meshes) | Particles use world pos as stable per-particle ID. |
| `Velocity.xyz` | Screen-pixels-per-frame motion vector | Re-extracts geometry + camera at `time - 1`. |

Per-attachment blend override (`glBlendFunci` for slots 1–4 with
`GL_ONE / GL_ZERO`) prevents AOV stacking across overlapping particle fragments
while keeping beauty additive on slot 0.

### Shading Modes

Knob on the Output page, applied to mesh draws (particles always use their
own pipeline and aren't affected):

| Mode | Behavior |
|------|----------|
| Shaded (default) | Per-pixel N.L diffuse + 0.15 ambient. Light from `Light3D` if connected, else a camera-relative headlight (Maya default convention). |
| Flat | No lighting — texture / per-vertex color only. |
| Wireframe | Solid white GL_LINES from triangle indices. |

`Viewport3D` has the same modes (`eWireframe / eFlat / eShaded /
eShadedWire`) — lighting in the viewport is per-face flat against a fixed
eye-space light direction. Procedural primitives use their per-vertex normals;
ReadGeo/Alembic use a cross-product face normal (CCW-from-outside assumption).

---

## Particle System (Phase 2 complete)

13 nodes (see Inventory). Architecture refactor 2026-04-06. Key bits:

- **Solver loop** — sub-stepped (default 4 sub-steps/frame) for accurate
  collision response. `Substeps > 1` scales the continuation displacement by
  the substep size so post-bounce particles don't overshoot.
- **Particle struct** — `(p.px/py/pz, vx/vy/vz, r/g/b/a, size, age, life,
  bounceCount, collided)` — 13 fields, packed for cache. `id` is stable across
  frames for deterministic per-particle data.
- **Geo collision** — plane / box / sphere collide helpers + ReadGeo BVH path
  (cached per-frame). `bounceParticle` reflects velocity, optional restitution.
- **Motion blur** — two independent paths:
  - Stretch cheat (`Motion Blur` knob): single-sample, geometry-stretch fake.
    Only active when `Motion Samples = 1`. Beauty-only — see WIKI.md for
    AOV interaction notes.
  - Multi-sample (`Motion Samples`): sub-frame renders → CPU-side averaging.
    Works on all modes, all AOVs.
- **Cycles parity** — `ccl::PointCloud` for sprites with per-particle vertex
  color + emission; native instancing for ParticleInstance (shared
  `ccl::Mesh`, one `ccl::Object` per instance, 3-step motion attribute).

---

## Build Dependencies

### Required (always)
- Qt6, Python 3, Boost, Cairo, PkgConfig (existing Natron deps)

### Optional — Alembic Support
```cmake
find_library(ALEMBIC_LIBRARY NAMES Alembic)
find_path(ALEMBIC_INCLUDE_DIR NAMES Alembic/AbcGeom/All.h)
# Sets NATRON_HAVE_ALEMBIC ON/OFF
# Enables ReadGeo and ReadAlembicCamera Alembic loading
```

### Optional — Cycles Support
```cmake
# Set NATRON_CYCLES=ON and provide NATRON_CYCLES_DIR
# Adds: WITH_EMBREE, WITH_OPENIMAGEDENOISE, WITH_OPENSUBDIV, WITH_OCIO, WITH_PUGIXML
# Links: Cycles libraries (session, scene, device, kernel, etc.)
```

### MSYS2 Packages (for Windows/MinGW build)
```bash
pacman -S mingw-w64-x86_64-alembic mingw-w64-x86_64-openimageio
# Cycles: mingw-w64-x86_64-embree mingw-w64-x86_64-openimagedenoise
#         mingw-w64-x86_64-opensubdiv mingw-w64-x86_64-opencolorio
```

---

## Smoke-Test Checklist

Quick post-build sanity sweep — not exhaustive. Detailed regression tests live
in `Engine/Dev/TODO.md` per subsystem.

### 3D Viewport
- [ ] Open Viewport3D tab — grid, axes visible, orbit/pan/zoom work
- [ ] Create Sphere3D — ImGuizmo handles appear when selected, W/E/R cycles
- [ ] Switch Shading dropdown through Wireframe / Flat / Shaded / Shaded+Wire — light orbits with camera in Shaded modes
- [ ] Camera look-through + gate outline draws letterboxed to camera aspect

### ScanlineRender
- [ ] Sphere3D + ScanlineRender → renders with default Shaded mode (no Light3D needed — fallback headlight)
- [ ] Add Light3D via Scene3D → render updates to use the placed light
- [ ] Toggle Shading Mode → output changes between lit / flat / wireframe
- [ ] Enable Depth + WorldPos + Normal + UV + Pref + Velocity AOVs → 6 planes appear at output
- [ ] All 4 particle modes render (Point/Disc/Sphere/Sprite); AOVs work on particles too

### Alembic + ReadGeo
- [ ] Single `.abc` mesh loads via ReadGeo, UVs visible
- [ ] Multi-mesh archive loads via ReadAlembicArchive, transforms chain correctly
- [ ] `.obj` mesh loads via ReadGeo, group dropdown populated

### Cycles
- [ ] Camera3D + Scene3D + CyclesRender → final-quality render
- [ ] All 12 Cycles AOVs available, cache invalidates per-frame on animation
- [ ] Volume3D + ReadVDB → renders volumes (CPU device required)
- [ ] Particle instancing renders thousands of objects efficiently

---

## Known Issues / TODO

1. **Volume shader path still uses fixed-function matrices** — `glMatrixMode` + `gl_ModelViewProjectionMatrix` survive in the volume passes. A future phase migrates them to explicit uniforms (after which `glMatrixMode`/`glLoadMatrixf` can be removed entirely from ScanlineRender).
2. **Particles + Depth/WorldPos** — only static Sphere mode contributes to depth-based AOVs (others disable depth writes for translucent blending). See `FUTURE_FEATURES.md` for the depth-only pre-pass design.
3. **Material3D 2D input baking** — experimental; renders connected 2D nodes to temp `.hdr` files via `renderRoI()`. Needs more testing with complex node chains.
4. **ScanlineRender PBR** — does not consume materials. Only texture from input 0 is sampled. Material system Phase 2+ deferred (see TODO.md).
5. **ScanlineRender shadows** — not implemented (Cycles only).
6. **Sprite particles texturing** — not implemented (legacy was flat-colored; GLSL migration preserved that). Recipe in `FUTURE_FEATURES.md`.
7. **OFX plugins** — When running from build directory, set `OFX_PLUGIN_PATH` to load Read/Write nodes.

---

## Development Timeline

| Date | Milestone |
|------|-----------|
| 2026-03-23 | Initial clone, Qt6 build, architecture decision (Path C Hybrid) |
| 2026-03-24 | Cycles standalone build, link into Natron, CyclesRender node, Light3D |
| 2026-03-27 | Animation cache fix (3 bugs) |
| 2026-03-28 | Material system (MaterialProvider, Material3D, per-object shaders) |
| 2026-03-29 | Viewport3D (ImGuizmo), undo, light icons, spot/area knobs, code cleanup |
| 2026-03-29 | ReadGeo rewrite, Alembic Cycles rendering, UVs, material support |
| 2026-03-29 | PBR texture maps (Normal, Roughness, Metallic, Emission) |
| 2026-03-30 | Texture tab reorganization, Material3D 2D inputs, documentation |
| 2026-04-06 | Particle solver architecture refactor (Phase 2) |
| 2026-04-07 | ScanlineRender particle modes (Point/Disc/Sphere/Sprite), 4x MSAA, multi-sample motion blur, instancing |
| 2026-04-08 | ReadVDB + OpenVDB integration; PrincipledVolume fire rendering; Cycles CPU-device NanoVDB |
| 2026-05-21 | Camera aspect-match + look-through + gate + viewport shading dropdown |
| 2026-05-22 | Phase 3A–3D: GLSL/MRT migration, 6 per-pixel AOVs (Depth/WorldPos/Normal/UV/Pref/Velocity) |
| 2026-05-23 | Phase 3E: particles migrated to GLSL, fixed-function path retired, AOVs on particles |
| 2026-05-23 | Shading Modes (Shaded/Flat/Wireframe) for ScanlineRender + viewport, headlight fallback |
| 2026-05-24 | Animated Alembic vertex meshes (ReadGeo + Archive), ReadGeo user TRS honored, viewport two-sided imported-mesh lighting, Camera3D V aperture project-aware by default |
| 2026-06-06/07 | Viewer native OCIO display/view (CPU then GPU float path); CyclesRenderPass live preview + AOV tab |
| 2026-06-15 | ColorChartMatch overhaul, Camera3D frustum display, 3D viewport on-demand rendering (Pause/Refresh, no 30fps timer) |
| 2026-06-17/24 | Project3D rebuilt as camera-projection material (Crop/Project-On in render + viewport); MergeMat (classic-Nuke material layering, ≤4 layers) |
| 2026-07-07 | CameraTracker matchmove suite ingested (detect/track/solve, PointCloudGenerator, LensWarp, KnobTracksTable, libmv/ceres core) |
| 2026-07-24 | Karma DCM fixes (DeepRecolor/DeepReformat), Houdini-style Delete-to-Blast point deletion + blasted-cloud→deep round trip; deep-suite audit + crash-trio fixes; DeepExpression 2.0; DeepFog registered |
| 2026-07-25 | Particle audit P0 thread-safety + viewport particle depth-ordering; provider sweep G0+G2; KillBox Cube3D bounds + Cube3D wireframe display; Templates menu + particle template pack |
| 2026-07-26 | **Cycles native deep EXR output** (Blender PR #154410 ported to standalone Cycles + full Natron wiring: Deep toggle, DCM alpha-only mode, merge thresholds, versioned `<pass>_deep.####.exr` sequences, CyclesRenderPass Output tab redesign, Deep Merge comp-tree button); PointsToParticles adapter node; DeepToPoints camera-rotation unprojection; DeepRead `####` sequence support; deep side-channel resolves through Dots |
| 2026-07-26 | Lock Transform (Camera3D + Alembic readers + CameraTracker auto-lock; panel/gizmo/look-through guarded); generic per-knob user lock (right-click → Lock Parameter, separate flag from enabled, serialized, curve-editor/dope-sheet gates) |
| 2026-07-27 | Nuke-style format management (New/Edit/Delete Format in every format dropdown, custom formats project-wide); drag-to-insert on plain node drag (no Ctrl); SphericalTransform multithreaded + abort-aware + size guards; Templates > HDRI > Basic HDRI (lat-long cube-face edit rig with custom LatLong4K format) |
| 2026-07-27 | **Particle shading pass**: ParticleMaterial node (PBR material on particles + tint/emission overrides); FIXED silently-black per-particle color in Cycles (reserved `vertex_color` std-attr name -> `particle_color`); velocity-based Cycles particle motion blur (was index-mismatched re-sim -> criss-cross streaks); Card3D collision as thin aspect-correct slab; ParticleAttribute v2 (Emission section, Random/Flicker sources, per-ID Variation with bias, hue jitter) + tabbed layout with Shape presets, on-demand curve editor, Range dropdown |
| 2026-07-27 | **Particle perf pass** (audit-driven): all force loops + ParticleAttribute fan out across cores (ParticleParallel.h helper); collision knobs resolved once per frame instead of ~13 evals + 11 string lookups per particle per substep; Turbulence2D halved (computed every sample twice); solver preVel scratch reuse; ParticleAttribute curve LUTs; emitter per-particle knob eval hoisted; wind gust seeded by particle ID (index-reshuffle pop fixed); emitter Card3D mask honors Uniform Scale |
| 2026-07-28 | Cycles cancelled-render guard (aborted renders no longer cached as black frames — also the old "empty Combined" mystery); ParticleEmitter Rotate X/Y/Z (shape + direction turn together, composes with the transform input, gizmo-compatible); clipboard/serialization knob factory gains the four custom Dev knob types (DevGradient/TracksTable/DevShuffleRouting/CyclesPassTable) — copy-paste of ParticleAttribute, CameraTracker, DevShuffle and CyclesRenderPassManager was broken |
| 2026-07-29 | **Particle trails** (Houdini particle-trail style): ScanlineRender Trail mode (multi-frame ribbons through real past positions, head/tail width-alpha-color taper, contextual knobs) + Cycles trails via ParticleMaterial (native curve ribbons, per-key attributes); ParticleSpawn **At Age (burst)** trigger (per-ID staggered mid-air bursts — fireworks/crackle) |
