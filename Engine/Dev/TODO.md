# Dev Nodes — Known Issues & TODO

- [x] **Viewport face colors on the GPU path, Transform3D pivot parity, material-knob snap-back, stale-bbox** — FIXED 2026-10-28 (`e4970f1f8`, headless-verified; `build.cmd 07-verify` DONE_OK after staging — the first 07-verify run failed on a stale openfx-io stage, the re-run was clean). (1) Viewport3D GPU mesh-cache fast path drew every merged-mode mesh flat grey (baked per-face file colors never reached the shader; archive entries fell back grey): the cache uploads a per-corner color VBO, the shader gained a color mode bit, the fallback tint carries the entry's file material color. (2) SceneGraph's rotationPivot re-compose pass rebuilt the group matrix from the raw knobs, stomping `getLocalMatrix`'s pivot sandwich and dropping the axis input (Transform3D with a user-set pivot rotated about the wrong point): the pass re-composes pass 1's matrix around the rotationPivot. (3) a same-file reload (mode flip / Object change / Reload / project open) re-seeded the material knob mirror, snapping dragged Roughness/Specular sliders back: re-seed only on a real file swap or while `materialKnobsMatchFile`. (4) `rgAbcMeshAt`'s animated-vertex rewrite missed `bumpMeshVersion` — viewport mesh-cache + group-bbox caches served a stale frame (stale bbox after loading another model / per frame). Plus: Re-build Materials moved to the Material tab. Verified by the t3d probe series (`tools/geoio-tests/out/t3d/t3d_log1..A`) + full battery (`out/verify_full2.txt` DONE_OK, Transform3D pivot renders `t3d_rz0.png`/`t3d_rz_piv.png`/`t3d_off.png`).
- [x] **Mixamo FBX: Cycles material shading wrong around the face** — CORRECTED + TRULY FIXED 2026-10-23 (headless-verified). The 10-22 "RESOLVED" verdict below was WRONG — the renders it blessed (`arc_f249.png`) still show the real defect: the whole body rendered as black translucent glass (yesterday's side-by-side against `mixamo.glb` made it obvious). Real root causes, ground-truthed with a standalone ufbx probe compiled against the vendored lib (`%TEMP%\opencode\ufbx_mats.c`, same load options as the importer): every Mixamo material is FBX-Phong with embedded diffuse + specular + gloss (odd exponent→roughness map) + normal; hair/eyelash also carry opacity maps. (1) **Glass look**: with `use_blender_pbr_material=true`, legacy FBX `TransparencyFactor` 1.0 (= opaque pre-2011 semantic) lands in `pbr.transmission_factor` and `mapUfbxMaterialArc` piped it straight into `transmission` = 1.0 → whole-body glass + white-firefly splotches. Fix: transmission is only mapped for genuine PBR shading models — builtin `UNKNOWN/LAMBERT/PHONG/BLENDER_PHONG` materials keep transmission 0. (2) **Dropped maps**: only the diffuse was staged; the gloss and normal maps are now staged too. (3) **ORM semantics**: new `GeoImportMaterial::ormMetallicEnabled` tri-state (default true; FBX sets it from `features.metalness.enabled`) consumed by `ReadGeoArchive`'s `EntryMaterialProvider` + the Re-build-Materials knob mirror — legacy-FBX gloss maps (B channel is GLOSS, not metalness) no longer plug into Cycles as metallic, killing the half-metal washed look. (4) Cycles packed-MR FIX (same day, user-picked "spec/Blender-correct both" target): the glTF spec multiplies the metallicRoughness texture's B by `metallicFactor` and G by `roughnessFactor`, but the Cycles binding REPLACED the scalar with the map channel — Blender exports non-metal assets with metallicFactor 0 while the MR texture still carries B=1, so Natron rendered the user's `mixamo.glb` as full copper metal where Blender itself renders matte. Fix in `CyclesRenderer.cpp createMaterialShader`: when the same file is staged as BOTH roughness and metallic maps (packed MR texture detection), Separate-Color G/B go through a Math-multiply by the scalar factors; standalone grayscale maps keep the Material3D knob's documented "overrides the slider" behavior. After the fix FBX and GLB both render clean dielectric (`Natron/tools/geoio-tests/out/mixamo_glbcmp/`: `fbx_f249.png` + `glb_f249.png` @ 13:16, pixel-mean verified; pre-convergence GLB copper look preserved as `glb_f249_v1metal.png`; FBX dielectric reference `fbx_dielectric_f249.png` matches Blender's own render of the same FBX from the 10-21 `bl_ref_*` ground truth). Follow-up same day: opacity maps + glTF texture alpha wired for BOTH paths (hair wisps / eyelash cutouts render — `fbx_op_f249.png` / `glb_op_f249.png` @ 13:57); the earlier "GLB renders a bit darker" delta is a Blender conversion artifact (identical staged texture pixels; Blender re-interprets FBX specular 1.0 → glTF specular 0.5), per user: ignore. Opacity maps (hair/eyelash) previously ignored by both import paths — CLOSED 2026-10-23 (GeoImportMaterial opacity/textureUsesAlpha + provider/Cycles wiring; see changelog). ORIGINAL 10-22 ENTRY (staging-artifact lesson below still valid, "renders CORRECTLY" claim retracted): RESOLVED 2026-10-22 (late). With a FULL rebuild + fresh `build.cmd 06-install` staging, the writer path renders the scene CORRECTLY: hair-only (`%TEMP%\opencode\arc_haironly.py`, `objectFilter='*Hair*'` + reverseNormals) = ginger-brown textured with warm two-point-light shading, and full model (`arc_single.py`) at 8 spp (`arc_f249.png`) AND 256 spp (`arc_f249_256spp.png`). Earlier same-night runs that looked black-glossy were a STAGING ARTIFACT, not an engine bug: `build-qt6\Renderer\NatronRenderer.exe` cannot run standalone (0xC0000135 — DLLs exist only in the 06-install stage), so the partially-restaged `Natron-install\Renderer` carried a stale pre-fix Renderer binary and the A/B comparisons mixed two engines. LESSON (agent workflow): after touching any Engine source, run `mingw32-make -C Natron/build-qt6 -j2 && cmd /c build.cmd 06-install` BEFORE headless writer-path A/B renders (earlier in the TODO string: UVs verify correct END TO END and the texturing was there all along: (a) ground-truth standalone ufbx dump (probes in `%TEMP%\opencode\ufbx_dump.c`) shows per-part UVs clean (per-corner, full 0..1 range, no degenerate runs); (b) merged ReadGeo [GEOIO] dump matches it exactly (first uv values identical, uvslots=72978 = per-part corner sum: Shoes 13778, Tops 9244, Bottoms 9626, Hair 9334, Body 27662, Eyelashes 214, Eyes 3120); (c) `[Cycles GEO]` debug (NATRON_DEBUG_SC=1) shows `uv == tri*3` exact for every archive entry; (d) fresh headless writer renders show BOTH paths TEXTURED — archive (`tools/geoio-tests/out/mixamo_face/wr_sc.png`) and Re-built group (`rr_face.png`/`face2.png`: brows, eyelids, nose, black nails, white shirt); head materials NOT corrupt: "shattered hair" is the asset's actual plate-shell hairstyle design — ufbx skin-eval truth (probes `ufbx_eval.c`): Hair is single-bone (head), all weights 1.0, eval == rest exactly (max deviation 0)). VERIFYING evidence for the resolution: (a) `[CYCMAT]` stderr (env-gated in `CyclesRenderer.cpp`) prints all 7 bindMaterial entries with correct per-part texture paths (e.g. `Remy_Hair_Diffuse_04a6398c66d62b04.png`) + base/rough/metal — material binding verified end-to-end; (b) `[Cycles LIGHTS]` prints light object tfm from the SceneGraph world matrix (components at indices [12][13][14], NOT [3][7][11] — the initial debug print had wrong indices and suggested a false lights-at-origin scare); (c) standalone Cycles referee `%TEMP%\opencode\cycprobe.exe` (link via `build_cycprobe.sh`: g++ against libcycles_*.a + NatronEngine CXX defines/includes rsp wrapped in `--start-group/--end-group` for archive scan order) renders the engine's own `dump_hair_t249.obj` BRIGHT with the same two lights — parity with Blender. Debug env gates added (all default-off): `NATRON_CYCLES_NOTEX` (skip base texture), `NATRON_CYCLES_NOSHADOW` (lights cast_shadow=false), `NATRON_CYCLES_TRANSPBG0` (force background opaque), `NATRON_CYCLES_NOTREE` (skip light tree). Remaining sub-items: (e) residual fine speckle at 256 spp still noticeably noisy (fine orange fireflies over the whole head vs the EEVEE referee) — suspect sampling/noise tuning (integrator already has Cycles' default sample_clamp_indirect=10), NOT material binding; (f) `rr_face`/`rr_full` rendered IDENTICAL from one script after a camera param change — the stale-camera-cache note below applies to the headless writer path too: CyclesRender does not re-render when knobs change after its first render — one camera per headless launch until fixed; (g) `objectPath` set headless did not scope a per-part ReadGeo (stays "All parts (merged)") — possibly needs '/Hair' full path or a reload trigger (probe when needed). Repro asset `tools/geoio-tests/assets/mixamo.fbx` (81 entries: 74 xform + 7 mesh).
- [x] **Mixamo FBX: skeleton/mesh scale mismatch (~10×/100×)** — FIXED 2026-10-19 (`c3d7b47d7`, user-verified "the scale matches"): ufbx emits skinned vertices in WORLD space (unit/axes normalization baked in) while entry geometry and every downstream transform compose in GEOMETRY space, so the ×100 cm normalization leaked into the skin path only; the FBX entry builder now remaps ufbx world-space skinned vertices to geometry space so skin output composes through the same chain as the rest pose. ORIGINAL NOTE (2026-10-19, user report): an animated FBX exported from Mixamo loads with the mesh and the skeleton disagreeing on scale (one of them ~10× or ~100× off), so the rig renders unassembled / giant / tiny. Sample asset: `tools/geoio-tests/assets/mixamo.fbx`.
- [x] **ReadGeoArchive: shading changes when the rig is toggled in the archive tree** — FIXED 2026-10-20 (headlessly verified, user GUI pass still welcome). `ReadGeoArchive::getEntryMaterialProvider` resolved the material for the incoming VISIBLE entry index directly in the FULL node list — as soon as the rig subtree was ticked off (74 skeleton transforms dropped out of `visible`), every mesh entry's visible index shifted and it shaded with whatever material sat at that position in the full list, falling through to the node-level material (reads as the bright default; in Cycles textures toggled on/off). Fix: remap the visible index to the stable FULL node index (`rt.data.nodes[visible[idx]]`, `visible[idx]` bounded) before the lookup AND key the per-entry material adapter cache by the full index so shading survives any visibility change. Other consumers already sat in this index space (`getSceneNodeAt` / `getMeshDataAt` / `getEntryWorldMatrix` map internally; Viewport3D and CyclesRenderer pass `SceneNode::archiveEntryIdx` in visible space). Sample asset: `tools/geoio-tests/assets/mixamo.fbx` (81 entries: 74 xform + 7 mesh; rig root `/mixamorig:Hips`). Verify: `Natron/tools/geoio-tests/readgeo_rigshade_verify.py` — Cycles renders rig-visible vs rig-excluded are bit-identical (deterministic base render x2 checked; EXR capDate timestamp zeroed before SHA so identical pixels hash equal); mesh count intact under the filter, silhouette unchanged. ORIGINAL NOTE (2026-10-19, user report): unticking the rig subtree in the archive contents tree visibly changes the mesh look — much brighter in the 3D viewport; in Cycles textures toggle on/off.
- [x] **ReadGeoArchive: Re-build Materials button** — FIXED 2026-10-21 (headlessly verified; user GUI pass still welcome). `ReadGeoArchive` gained a `rebuildMaterials` button (File page, next to Reload): `rebuildMaterialsSet()` snapshots each visible mesh entry (FULL node walk order under `archiveMutex`), then builds a standalone node set beside the archive that **replicates its output 100%** — nothing connects back: a root `Group3D` named+labeled `Group3d_RebuiltMaterials_NN` (NN counts previous rebuilds in the project via a `getProject()->getNodes()` label scan, set through `kCreateNodeArgsPropNodeInitialName`) placed RIGHT of the generated chain (data reads left to right: Material3D @px+460 -> part ReadGeo @px+620 -> sub Group3D @px+780 -> root @px+940) carrying the archive's user TRS (rotationPivot not mirrored — single-part ReadGeo has no knob for it), one **ReadGeo** per part scoped via its Object dropdown rank (`objectPath` = 1-based mesh rank; label = part full path) + its **Material3D** (label `<part>_mat`, knob mirror via `setRebuildMaterialKnobs`) wired into the ReadGeo's Material input, sub-`Group3D`s chaining every 8 parts (`GROUP3D_MAX_INPUTS`) labeled with the root name, persistent message on completion. Mesh parts WITHOUT a file material still get a plain ReadGeo (no Material3D) so no geometry is dropped. FBX **embedded textures stage into a same-named `.fbm` side folder next to the source file** (DCC convention — `mixamo.fbx` -> `mixamo.fbm/`): `importWriteEmbeddedTexture` gains optional `outDir`/`outName` (TEMP fallback preserved; name sanitized + 16-hex content dedup), threaded through `resolveUfbxTextureArc`/`mapUfbxMaterialArc`/`loadFbxArchiveImport` (`ReadGeoArchiveFbx.cpp`); glTF mirrors this with a same-named **`.glm`** folder (`model.glb` -> `model.glm/` — `resolveCgltfImage` gains `sideDir`/`sideName`, `loadGltfArchiveImport` stages EVERY embedded image up front (GLB buffer views + data URIs, incl. textures no material references), external file URIs stay untouched). NOTE: `Node::setPosition/getPosition` are NodeGui-backed — headless probes read back (0,0); positions only materialize in the GUI. Two subtleties that made replication exact: (a) the Material3D's **texture colorspace** must be set explicitly — EntryMaterialProvider hardcodes `getMaterialDiffuseColorspace()="sRGB"`, but a fresh Material3D's default is the first sRGB-ish OCIO entry whose id (e.g. `rrt_srgb`) passes through `materialColorspaceToCycles()` verbatim, decoding the albedo texture differently (small-but-systematic rim/terminator shading errors, mean err 0.006 stable up to 4096spp — a REAL delta, not MC noise: alpha masks matched to sub-pixel AA, sampling stays deterministic per graph); `setRebuildMaterialKnobs` now selects the exact "sRGB" entry for both colorspaces. (b) `archiveFps()/frameOffset` have no ReadGeo counterpart — noted as non-replicable edge cases. Verify: `Natron/tools/geoio-tests/readgeo_rebuild_materials_verify.py` — archive rendered twice (determinism PASS) then the rebuilt set pixel-compared with idiff (`REBUI_PASS`, 1024spp; also PASS at 4096spp in `out/rebuild_noisetest`). TESTING LESSON: never `app.deleteNode(writer)` after `app.render()` mid-session — it poisons subsequent renders in the same session (zeroed/missed EXR outputs); keep writers alive and pixel-compare (EXR metadata differs across files, so byte/SHA equality is unattainable). Original spec (2026-10-19 user request, clarified 2026-10-20): for EACH material-bearing part TWO nodes — a **ReadGeo** scoped to that part via its Object dropdown + its **Material3D** wired into the ReadGeo's Material input (images: diffuse, normals, …,) — assembled hierarchically under **Group3D**. A per-part **Material Override is NOT part of the set**: the override can only fire with an ArchiveProvider upstream (SceneGraph consumes `matOverrides` solely in the archive emission branch, SceneGraph.cpp:613) so it would be inert in a per-part plain-ReadGeo chain — with the standalone set the Material3D binds through ReadGeo's own material input instead. Material Override FBX/glTF support was fixed separately 2026-10-20 (`e0b450477`: the GUI picker resolves any ArchiveProvider; the SceneGraph rule engine was already archive-agnostic — verified `OVERRIDE_FBX_PASS` headlessly on mixamo.fbx: rule fires on listed paths, no false match on unlisted). User decision 2026-10-19: assemble with **Group3D** (it already provides the SceneGraph parent-under-a-transformed-group machinery); the dedicated **TransformGeo and MergeGeo nodes are PARKED** — Group3D has the needed functions. Grounding: SceneGraph PASS 2 handles group parenting, Scene3D collects multi-input scenes, per-entry file materials (`ArchiveProvider::getEntryMaterialProvider`) supply the values the Material3D pair must carry across; ReadGeoArchive holds a single-part Object dropdown today, ReadGeo already has the per-part one.
- [x] **Geo file sequences (FBX/GLB/GLTF/OBJ/ABC)** — DONE 2026-10-25 (all five batteries DONE_OK; fixtures at `C:\Users\filmc\Documents\OpenCode_realflow-mcp\spikes\liquid_out\out\{abc,fbx,obj}_seq`). The original .abc exclusion was later reversed by user decision — abc sequences work too. Implemented across ReadGeo (single + merged + multi-emit) and ReadGeoArchive: **Gather Sequences** decides pattern-ness AT FILE-CHOICE time (`916e39b76` "Gather Sequences on ReadGeo/ReadGeoArchive", dialog selection practice `3689c4ae2`), plain `#` patterns accepted on the file knob; per-frame resolved-path substitution + reload keyed by the resolved path; the per-frame file swap serialized on the node data mutex; sequence frames are NATIVE to the timeline (frameOffset does not remap them — ResetHeld fallback when a frame's file is missing). Timings committed from the batteries: readgeo_gatherseq_test.py (geo/fbx/obj/archive animates + clamps), readgeo_obj_multi_test.py + readabc_unified_test.py (seq per-frame in multi-emit mode, obj via parseObjArchiveMulti LRU, abc via ensureAbcSequenceFrame LRU), readgeo_lru_sweep.py (49/49 frames, bounded-memory scrub). ORIGINAL ENTRY (2026-10-18) for the record: no per-frame pattern expansion, ReadVDB-template design notes, Frame Offset/FPS semantics decision.
- [x] **USD cameras/lights import + shared-parse Re-build Materials** - DONE 2026-12-01 (headless-verified; `usd_camlight_test.py` + `usd_rebuildmaterials_test.py` DONE_OK; `usd_read_test.py` 18/18 incl. the new fixture). (1) **Import Cameras / Import Lights** buttons on the File page (same row as Reload): `listUsdSceneObjects()` in `ReadGeoArchiveUsd.cpp` makes a second, light tinyusdz pass collecting `UsdGeomCamera` + UsdLux prims with their REST world matrix (stage `metersPerUnit`/`upAxis` root matrix baked, chain-composed like `worldMatrixAt`). `ReadGeo::importUsdSceneObjects` decomposes T/R (RotationConventions) and spawns Camera3D / Light3D nodes with lens + light type/color/intensity/exposure/size mapped, then wires this ReadGeo plus the new objects into ONE Scene3D labelled `USD_Scene_<node>` (found/reused on repeat clicks; 8-input cap warned). tinyusdz quirks handled: RectLight is detected by prim type NAME (the parser gives it an out-of-range type-id) and falls back to default size; DistantLight has an empty element name so it gets a synthesized label. Hand-authored fixture `tools/geoio-tests/assets/usd_camera_lights.usda`. (2) **Re-build Materials no longer re-parses per part**: `ReadGeo::adoptSharedArchivePart` seeds each per-part ReadGeo from the parent single parse using a minimal, self-contained archive (`rgBuildMinimalPartArchive`: ancestor chain renumbered + that one mesh, SHARING the MeshDataPtr) instead of setting filename (which re-read the whole file N times - the Classroom 782-mesh freeze/OOM). Wrapped in `progressStart`/`progressUpdate`/`progressEnd` (GUI pumps events, Cancel works). Rebuilt parts are static rest pose (works for glTF/FBX/USD alike). Root cause: 782 parts x ~35 s parse = hours + OOM; now one parse + N cheap views.
- [x] **USD import second pass - lights nesting, camera lens units, browsable Archive Contents, textures** - DONE 2026-12-01 (classroom.usdc probed directly). (1) **Camera lens units**: some exporters write UsdGeomCamera lens values in SCENE units, not mm (classroom: focal 0.25, hAp 0.32, vAp 0.18 = metres); the Camera3D knobs clamp at min 1.0 mm, so they showed 1.0/1.0/1.0. `usdFillCamera` now detects a sub-1.0 focal length and converts the authored set to mm (`value * metersPerUnit * 1000`); classroom Camera_002 now imports 250/320/180 mm. clippingRange is scaled by metersPerUnit too. (2) **Imported lights/cameras are grouped into nested Scene3D nodes** when > `SCENE3D_MAX_INPUTS` (classroom has 11 lights + 1 camera + readgeo = 13 leaves): `rgRelayoutSceneTree` keeps `cap-1` leaves per scene and gives the last slot to a child Scene3D, recursing - every object stays reachable (never dropped, no more "left unconnected" warning). Re-running either import folds the existing leaves back in and relayouts the whole tree, so separate camera/light clicks share ONE tagged `USD_Scene_<node>` tree. (3) **Archive Contents is always browsable**: `ArchiveTreeWidget` no longer hides in single-mesh mode; it populates from `rt.data` and just drops the checkboxes / blocks writes while `!_modeVisible` (inactive), so the hierarchy can be inspected without switching modes. (4) **USD texture/material networks**: `usdFillMaterial` now follows each `UsdPreviewSurface` input's connection to a `UsdUVTexture` (resolved through `Shader::value`, same as the preview surface) and fills the GeoImportMaterial map paths - diffuseColor -> diffuse map, normal -> normal map (dropped when it equals the albedo file, an exporter quirk seen in this corpus), roughness/metallic -> packed MR when they share a file else grayscale roughness, opacity -> alpha (same file as diffuse sets textureUsesAlpha). Asset refs resolve against the USD file's directory; a textured material gets a white base tint so the 0.8 default doesn't darken it. classroom now resolves 70/108 material diffuse textures + 34 normal maps (+ scalars for the rest). (5) **Multi-emit crash guard**: frame evaluation is now serialized per runtime (`GeoArchiveRuntime::evalMutex`) - tinyusdz Stage lookups and `ufbx_evaluate_scene` are not thread-safe, and the GUI viewport + render thread could evaluate the same runtime concurrently (plausible cause of the first-open 3D viewport crash in multi-mesh mode). Headless suite still DONE_OK (usd_read 18/18, camlight, rebuildmaterials).
- [x] **USD import third pass - lens realism, file filter, tree cameras/lights, rebuild layout/Backdrop** - DONE 2026-12-01 (classroom.usdc; suite DONE_OK). (1) **Camera lens realism**: the scene-unit values are now re-expressed on a standard 24.576 mm film back preserving the focal/aperture ratio (same FOV), so classroom imports 19.2 / 24.576 / 13.824 mm instead of the absurd 250/320/180 (or clamped 1.0) - realistic, and V matches the default 13.824. Only the ratio drives FOV, so framing is unchanged. (2) **File-open dialog defaults to supported types**: `SequenceFileDialog::setDefaultFilter` used `*.*` whenever a knob had several extensions (so ReadGeo listed every file); it now joins the knob's accepted globs (`*.obj *.fbx ...`) as the initial filter; `*.*` stays in the menu. (3) **Archive Contents lists cameras/lights**: `GeoArchiveResult::sceneObjects` (path/name/type) is collected during the USD parse (in-memory, no extra pass) and appended to `getEntryTree` as root entries labelled `[Camera]`/`[Light]`. (4) **Re-build Materials layout**: the generated tree is placed in the empty region to the LEFT and BELOW all existing nodes (computed from current node positions/sizes), packed in a 16-row grid, and wrapped in a `Backdrop` labelled "Re-built Materials" - no more nodes dropped over existing ones. (5) **Rebuilt ReadGeo now shows its source `filename`** (set under the isLoading guard so it does not re-parse); previously only the Object dropdown was set - the node worked because it holds the shared parsed runtime, but it looked file-less. (6) **USD normal maps disabled** for now: several classroom materials wire AO/roughness images into `inputs:normal`, and using them as tangent-space normals caused sharp black shading artifacts on rebuilt materials; diffuse/roughness/metallic/opacity stay. (7) Rebuilt parts' Backdrop/positions are GUI-only (Node::setPosition/setSize are NodeGui-backed; headless probes read 0,0). PENDING: move the Exclude Paths knob underneath the Archive Contents tree (needs a settings-panel restructure - the tree is appended after all knob pages); 3D-viewport per-node locator/gizmo sizing (asked user).
- [x] **Archive-tree Exclude Paths field + zoom-adaptive viewport locators** - DONE 2026-12-01 (GUI changes; build + headless suite DONE_OK). (1) **Exclude Paths under Archive Contents**: the engine `excludedPaths` knob is secret; the ArchiveTreeWidget now shows a multi-line "Excluded Paths" field + "Apply Excluded Paths" button directly UNDER the tree, bound to that knob (Apply writes it under the same `_applyingExcluded` guard the checkbox path uses, then rebuilds). The field is disabled together with the checkboxes in single-mesh mode. (2) **3D-viewport locators are now screen-space constant**: `Viewport3D::drawTransformNode` used a fixed world-size axis/diamond (`locatorSize`, default 0.8), so the per-archive-entry RGB axis crosses ballooned into a viewport-spanning web at model scale (classroom's 782 entries). It now derives the world size that projects to a constant ~55 px footprint at the node's depth from the live GL projection/model-view (perspective depth-aware, orthographic depth-independent) and the real viewport height; `locatorSize` acts as a relative multiplier on that pixel size. Applies to all transform/archive-entry locators uniformly.
- [x] **Imported lights/cameras: renderer-visible nesting (Group3D) + Backdrop** - DONE 2026-12-01 (classroom.usdc: 11/11 lights + 1 camera reachable; suite DONE_OK). Root cause of "not all lights connected": overflow was grouped under nested **Scene3D** nodes, but the renderers (ScanlineRender's light/geo walk) only recurse **Group3D**, not a Scene3D input - so the extra lights/objects were connected in the graph yet invisible to the render (matching "no output in Cycles" for the overflow branch). `rgRelayoutSceneTree` now uses **Group3D** overflow containers (Group3D has 8 child inputs + an axis input; `rgContainerChildCount` excludes the axis), which both ScanlineRender (findLightInGroup) and SceneGraph/Cycles traverse. `rgGatherSceneLeaves` recurses Scene3D *and* Group3D so repeat imports merge into one tree; old nested-Scene3D children are skipped (left disconnected) and replaced by Group3D on the next import (migration). A **Backdrop** (label `USD_Import_<node>`, reused each import) now wraps the whole imported cluster. Probes: classroom Import Lights + Import Cameras -> 1 Group3D, 11 lights + camera all reachable, 1 Backdrop; Camera_002 knobs sane (tx/ty/tz ~2.58/1.09/4.47, lens 19.2/24.576/13.824, near 0.1 far 100, perspective). CRASH (camera double-click) investigated: WER APPCRASH c0000005 in Natron.exe (prev build, fault offset 0x63d586); addr2line (offset drift caveat) points into a `Node::Implementation` unique_ptr accessor -> a dangling/freed Node, not the lens/clips. Not reproducible headlessly. Next if it recurs: enable WER LocalDumps for a symbolized stack.
- [x] **Import placement/backdrop + foldable Exclude Paths + normal-map filter** - DONE 2026-12-01 (suite DONE_OK). (1) **Import Cameras/Lights no longer overlaps existing nodes and the Backdrop is tight**: the cluster (tagged Scene3D + cams/lights + Group3D overflow) is placed below ALL existing nodes (bounds from getPosition/getSize, empty region), and the Backdrop bbox is computed over ONLY the imported cluster (scene + created nodes + `USD_SceneGroup_*`), padded 60 px - it no longer encloses the ReadGeo or pre-existing nodes nor spans empty space. (2) **Excluded Paths is back ABOVE the Archive Contents and foldable**: reverted the under-tree QPlainTextEdit/Apply widget; the `excludedPaths` string knob is now a child of a `KnobGroup` ("Excluded Paths", default collapsed - the group checkbox hides the children until expanded) so it is consistent across archive nodes and takes no space when folded. (3) **Normal maps re-enabled with a name filter**: USD `inputs:normal` textures are imported only when the filename looks like a normal map (normal/_nrm/_norm/norm_/bump); the classroom asset wires AO/roughness images into normal, so those are skipped (no black artifacts) while real normal maps still import. NOTE: the "ruined scene" in the latest report (sparse/black render) is most likely the REBUILT set rendered without lights/camera (Re-build Materials emits geometry+materials only) or underlit light units - not the absence of normal maps; needs confirmation against the imported-scene render.
- [x] **Import layout/backdrop polish + tree camera/light rows OFF** - DONE 2026-12-01 (suite DONE_OK). (1) Imported cluster is placed just below the ReadGeo (close, not far down the graph), pushed down only until its approximate rectangle no longer overlaps an existing node; cameras at px-240, lights at px+240, overflow Group3D at scene+560+300*level. (2) Backdrop bbox uses CONSTANT node footprints (200x90) over ONLY the imported cluster (scene + created + `USD_SceneGroup_*`) - the previous `getSize` could report a large group/backdrop box, making it far taller than the nodes; now tight. (3) Archive Contents: camera/light `sceneObjects` rows (`ArchiveTreeEntry::isSceneObject`) now show an UNCHECKED checkbox that cannot be toggled - onItemChanged reverts them, redisplayChecks keeps them OFF, and writeExcludedPathsToKnob skips them (importing cameras/lights stays a separate button action). CRASH STILL OPEN: double-click camera -> c0000005 at Node::getPluginID (Node.cpp:3725) = a dangling Node; WER LocalDumps needs admin (reg add denied here). Next: enable HKLM LocalDumps (elevated) or run under gdb to capture the caller stack.
- [x] **Self-contained imports, analytic tight backdrop, Rebuild OUTPUT node** - DONE 2026-12-01 (suite DONE_OK). (1) **Imports are now self-contained**: each Import Cameras / Import Lights click creates its OWN new `Scene3D` (`USD_Scene_<node>_N`) + own `Backdrop` (`USD_Import_<node>_N`), holding only this ReadGeo + the freshly created objects. It never reuses/taps an existing scene, never gathers a previous import's leaves, so importing cameras no longer disturbs a lights import (and vice versa) and nothing auto-connects to existing nodes; each import ends at its own scene node. (2) **Backdrop bbox is analytic** from the known placement formulas (no live getPosition/getSize, which are GUI/zoom dependent and produced absurd heights); only this import's scene + created nodes + its Group3D overflow containers are covered. Camera/lights placed just below the ReadGeo (cameras px-240, lights px+240, groups scene+560+300*level). (3) **Re-build Materials output node is unmistakable**: the root Group3D is light-green (`setColor(0.55,1.0,0.55)`) and labelled `Group3d_RebuiltMaterials_N [OUTPUT]` - that is the node to connect downstream. NOTE on "disabling the source ReadGeo disables rebuilt materials": rebuilt per-part ReadGeo nodes hold their own adopted archive (shared MeshDataPtr) and are not downstream of the source; with the now-obvious green OUTPUT node, connect THAT to the scene (if the render still dies when the source is disabled, the render was wired to the source, not the rebuilt output - confirm against the green node). CRASH still under watch: self-contained fresh scenes + tight backdrop change the double-click path; retest.
- [x] **USD Phase 2 — animation via tinyusdz** — DONE 2026-12-01 (headless-verified). The Stage is now retained on the archive runtime: `loadUsdArchiveImport(path, &usdStage)` moves the parsed Stage out; `freeUsdStage` releases it (dtor + `GeoArchiveRuntime::clear`). `evaluateUsdArchiveFrame(stage, data, srcTime, …)` re-samples per frame: transform nodes via `GetLocalTransform(prim, &reset, tc, Linear)`; mesh `points`/`faceVertexCounts`/`faceVertexIndices` via `get_*(tc)` and `st` via `flatten_with_indices(tc)` when a rebuild is needed. Time code = `(data.animTimeBegin + srcTime) * tps`, `tps` = stage `timeCodesPerSecond` (24 default); range from authored `startTimeCode`/`endTimeCode` else the min/max sampled key. Points-only deformation takes a fast path (copy rest mesh, replace vertices → preserves topology/UVs and the runtime `reverseWinding`); topology/UV animation rebuilds and re-applies `reverseWinding` via the new `GeoArchiveResult::reverseWinding` flag. `GeoArchiveRuntime::loadFile` marks USD animated from `animTimeEnd > animTimeBegin`, so the info line reports `| anim`. Verified: `tools/geoio-tests/probe_usd_anim.py` (hand-authored `assets/usd_anim_cube.usda`, time-sampled translate + points) renders frame 1 vs 24 → `[GEOIO-USD-EVAL]` signatures change (tc 1→24, nodeSig 520→665, vertSig 84→146, 24 UV corners) and the PNG CRCs differ; `tools/usd-samples/usd_read_test.py` 16/16 PASS including `1 parts, 8 verts, 6 faces | USD | UVs | anim` and `~23f anim` in multi-emit. Skinning/morphs, instancers, composition arcs, cameras/lights, texture networks and GeomSubset splits remain deferred.
- [x] **USD read via tinyusdz** — PHASE 1 DONE 2026-11-30 (static import, headless-verified; build/install/07-verify green). Vendored tinyusdz `a597ae4f5` under `Natron/libs/tinyusdz/` (reader only; see `libs/tinyusdz/LOCAL_PATCHES.md` for the MinGW patches), gated by `NATRON_HAVE_USD` (default ON) with a stub that reports "USD support not built" when off. `ReadGeoArchiveUsd.cpp` loads `.usd/.usda/.usdc/.usdz` (extension auto-detect by tinyusdz magic) into the existing `GeoArchiveRuntime`/archive contract, so both Output Single Mesh modes work with zero changes to the glTF/FBX/OBJ/ABC paths. Delivered: full Xform hierarchy via `GetLocalTransform` (row-vector→column-major transpose; `!resetXformStack!` treated as normal local), n-gon faces with per-corner UVs (`st`, Constant/Uniform/Varying/Vertex/FaceVarying), `Orientation` left-handed winding flip, stage `metersPerUnit` scale + `upAxis Z→Y` root matrix, per-mesh `material:binding` → `Material.surface` → `UsdPreviewSurface` scalar/color factors (diffuse/emissive/roughness/metallic/opacity/IOR/specular) de-duplicated by material prim path, Material/Shader/light/camera subtrees pruned from the emitted hierarchy. Material/emissive textures, animation/skinning/morphs, instancers, cameras/lights, GeomSubset multi-material splits, and composition arcs (references/payloads/variants) are explicitly deferred (`do_composition=false`). Render-verified headlessly (Y-up and Blender Z-up cubes: correct square silhouette, +Y placement, red roof; green Z-up cube proves the axis conversion). Repro corpus generator: `tools/usd-samples/make_usd_samples.py` (Blender, tracked); assets local/gitignored; smoke test `tools/geoio-tests/usd_read_test.py` (all 12 single/multi legs PASS, DONE_OK). Build-script robustness: `06-install`/`07-verify` now SKIP the optional ofxlab plugins when `ofxlab-build/` is absent (this box had none, which had made both phases fail despite a good build). Original note (2026-10-18): .usd/.usda/.usdc into the existing archive contract on ReadGeo with Output Single Mesh off (ReadGeoArchive is now a hidden alias, 2026-10-25). OpenUSD proper is a no-go under MinGW for now. WriteGeo (OBJ/GLB) remains PARKED by user decision 2026-10-18.
- [x] **Merge ReadGeo + ReadGeoArchive into one node** — DONE 2026-10-25 in three phases (implemented as the dual-mode uber-node, user-verified batteries; `d27aa6538` phase 1 glTF/FBX, `afa0cd19f` phase 2 OBJ, `37defc58a` phase 3 Alembic — see `tools/geoio-tests/READGEO-UNIVERSAL-STATE.md`). Delivered: ReadGeo implements `EffectInstance + MaterialProvider + MeshProvider + ArchiveProvider` over the shared `GeoArchiveRuntime`; the **Output Single Mesh** knob (ON = classic single mesh, OFF = multi-emit hierarchy) replaces the planned Output choice; consumer contract resolved exactly as designed — SceneGraph's mesh branch nulls `meshProv` when the dual node reports `isMultiEmit()` (the "no structural fall-through" black-render lesson), ScanlineRender/extractGeometries and CyclesRenderer mirror the same guard, per-format hierarchy dispatch (glTF/FBX via the archive engine, OBJ per-group emitted, abc via the in-node `rgAbc*` engine — no file materials, no bake pass, frame-by-frame natively). Project-load compat kept the easy way: ReadGeoArchive / ReadAlembicArchive stay REGISTERED untouched — no plugin-ID alias was needed. Mode-scoped knob pages and the "node knobs as override" hierarchy material story were NOT merged-in: the archive side still carries the other node's knob/snapshot shape (safe subsets only — see the state doc's locked decisions). NEW-capability follow-ups: unified node in multi mode has no node-level material override UI; hierarchy reports for obj are flatter than the archive race's; LEGACY NODE REMOVED 2026-10-25 (user decision): ReadGeoArchive is gone, its plugin ID kept as a hidden deprecated ALIAS to ReadGeo (same BuildEffect) so old projects load in hierarchy mode; ReadAlembicArchive stays registered untouched. Original spec (2026-10-21) below for the record: Output [Hierarchy | Flattened] knob, precedence resolver across SceneGraph::rebuild / ScanlineRender::extractGeometry / CyclesRenderer, aliasing for project load, 2-4 day estimate, verify across viewport/Scanline/Cycles.
- [ ] **Known limitation (confirmed 2026-10-18, re-verified open 2026-10-25): merged/file meshes render single-material** — merged ReadGeo meshes and archive entries shade with one flat color in ScanlineRender; the file's per-part materials / baked face colors don't show. Since the uber-node merge this spans ALL formats ReadGeo reads (the abc merged path fills no vertex colors at all — only gltf/fbx parts get the per-part file color). The 3D viewport (per-part tint) and Cycles (per-entry materials + face colors) consume them correctly; ScanlineRender's GLSL pipeline has no face-color / per-part-material input yet. Fix shape when picked up: plumb `MeshData::vertexColors` (per-corner, parallel to faceIndices) + the entry material's diffuse map through `kBeautyFrag` — the same data the Cycles `geo_face_color` attribute consumes. Left as a limitation by user decision (2026-10-18).
- [x] **ReadGeo single-mesh mode on PointInstancer scenes** — FIXED 2026-12-07 (headless + render-verified). `Output Single Mesh` is the default, but single mode built its part list from mesh NODES only; a PointInstancer's prototype meshes have no owning node, so `loadSceneGeo` found zero parts and errored `USD: no triangle geometry found in the file` even though the file has geometry (city). `geoBuildSceneMeshCore` now gathers every instance (`instancerWorld * instanceTransform`), appends each prototype-mesh copy (UVs/face colors/material slots preserved), and counts instances toward the heavy-build progress/cancel gate; `loadSceneGeo` no longer errors when only instancers exist and reports `| N instancers, M instances` in the info line. Verified: city single `0 parts, 80360000 verts, 24380000 faces | 1 instancer, 40000 instances`; 4-instance fixture single render shows the two red + two green cubes at the authored transforms; `usd_read_test` 18/18. NOTE: hierarchy mode (`Output Single Mesh` OFF) remains the efficient path for large instanced scenes.

- [x] **Cycles near-clip sliced close geometry (clip.ntp city)** — FIXED 2026-12-07 (render-verified). CyclesRenderer hardcoded `set_nearclip(0.1)/set_farclip(10000)` and ignored the source CameraProvider, so a scene re-expressed to small metres (USD `metersPerUnit=0.01`: the PointInstancedMedCity assembly is only ~2 m across, camera inside it) had everything within 10 cm cut away by the near plane — the render showed a straight diagonal missing band with sliced building walls while the 3D viewport was complete. The camera clip planes now ride `CyclesPassPrepared.camNear/camFar` from `CameraProvider::getCameraNear/getCameraFar` through `renderToBufferWithCameraMultiPass` into `syncSceneWithCamera` (defaults 0.1/10000 when no camera), matching ScanlineRender; unusable values fall back. Verified: re-rendering `clip.ntp` with the fix removes the near cut (foreground buildings render to the bottom of frame; PNG 1.16 MB -> 1.90 MB, avg background 184 -> 172); city `usd_read_test` 18/18 and `usd_camlight_test` DONE_OK. NOTE: far clip now honours the authored camera too.

- [x] **Crash: access violation on a node destroyed during render (zombie Node)** — HARDENED 2026-12-07 (root cause from the WER dump: GUI crash `c0000005` at `Natron.exe+0x694af0` = `Node::getNInputs()`, called from `Node::getPreferredInputInternal()`). `doDestroyNodeInternalEnd()` resets `_imp->effect` asynchronously while a render thread (viewer/preview engine, chained upstream evaluation) may still hold the Node → its accessors dereferenced a null effect. Observed when a background render (`Natron.exe -b -w … --IPCpipe …`, `ProcessHandler`) ran while the GUI had a second/new project open (two windows `blank.ntp` + `Untitled.ntp*`; a 16 KB autosave was written). Hardening (defense-in-depth, no behavior change for live nodes): `Node::getNInputs()` returns 0 and `getPreferredInputInternal()` returns -1 when the effect is gone; `Node::isNodeDisabled()` treats a zombie as disabled; `EffectInstance::renderRoI/renderRoIInternal/isIdentity_public/getRegionOfDefinition_public` hold the NodePtr and bail out (`Aborted`/`Failed`/identity) when the Node/effect is gone; `getComponentsNeededDefault`, the transform-chain walk and `getPreferredInputNode` callers null-check `getNode()`. Verified: build + `usd_read_test` 18/18; Cycles fixture renders are byte-identical to before the change. NEXT if it recurs with a different stack: enable WER LocalDumps (admin) and make teardown abort/join downstream render engines before resetting the effect — these guards stop the null-deref class but do not remove the underlying teardown race.

Tracking known bugs, incomplete features, and planned improvements.

---

## My TODO (user priorities)

- [ ] **[STRATEGY 2026-12-05] USD import target = OpenUSD; freeze tinyusdz.** Do not implement new USD features in tinyusdz (PointInstancer, UsdSkel/skinning, morphs, composition arcs, GeomSubset multi-material, NURBS/curves, time-sampled enum parsing, deeper UsdShade) — they will be redone on the OpenUSD path. tinyusdz gets only shipped-path correctness/crash fixes (e.g. the 2026-12-05 RectLight reader registration) and harness-green work. OpenUSD prerequisite to resolve first: pxr ↔ MinGW/MSVC ABI (candidate paths: out-of-process pxr helper, C-ABI shim DLL, or link pxr). **SCOPE + PHASE-1 HELPER DONE 2026-12-05 — `Engine/Dev/OPENUSD-SCOPE.md`**: ABI resolved in favour of an **out-of-process pxr helper** run by Natron's bundled Python 3.14 + the `usd-core` cp314 wheel; Natron never links pxr. Shipped (opt-in via `NATRON_USD_OPENUSD=1`, tinyusdz fallback): `tools/usdhelper/usdhelper.py` emits a neutral archive (`tools/usdhelper/NEUTRAL-ARCHIVE.md`) read by `ReadGeoArchiveUsdNeutral.cpp`; it composes references, deinstances, imports meshes/materials/`displayColor`, tessellates curves, and emits **native PointInstancer records** (40k city instances parsed). Verified through Natron: smoke 17/18 (anim leg pending static-v1), city/classroom/humanfemale load. **NEXT:** USD import is now OpenUSD-helper-first (auto-discovered from the staged `bin/usdhelper`). **DONE 2026-12-07: instancer prototype rows + per-prototype material overrides** — the helper emits prototype/mesh prim paths, names and instance counts; `ReadGeo::getEntryTree()` synthesizes instancer/prototype/mesh rows (5th "Instances" column, browse-only prototype rows), the Material Override picker can target them, and `SceneGraph`/Cycles apply per-prototype overrides (verified with a 2-prototype fixture: overriding `prototype_0` changes only its instances). Remaining polish: eventually removing the tinyusdz USD fallback. **DONE 2026-12-06:** (a) helper-backed Import Cameras/Lights (`cameras[]`/`lights[]` + `listUsdSceneObjectsViaHelper`, reuses the `.usdarc`, tinyusdz fallback; `usd_camlight_test` DONE_OK both paths); (b) native instancer rendering (ArchiveProvider API, `eSceneNodeInstancer`, Cycles shared `ccl::Mesh` + per-instance `ccl::Object`, Scanline `GeoData::instanceTransforms`, Viewport) — `city` rig IoU 0.998–0.9998 / EV ±0.03 / PSNR ~72 dB, plus a flatten_usd.py fix that had erased PointInstancer arrays; (c) xform/point animation samplers in the neutral archive + `evaluateUsdNeutralArchiveFrame` — `usd_anim_cube` pixel-identical to tinyusdz, smoke suite 18/18; (d) `06-install` stages an official CPython 3.14 embeddable + usd-core 26.11 wheel at `bin/usdhelper`, `07-verify` runs `usdhelper --version` + a fixture round-trip (DONE_OK), and `usdOpenUsdHelperEnabled()` defaults ON when the bundle is present. The backend-independent renderer-only tasks (quadratic light bridge, point-light size/power) are DONE — see below. Full rationale: `RESEARCH_GAFFER_REUSE.md` → "OpenUSD decision (2026-12-05)".
- [ ] **[PERF-PLAN 2026-12-06] Follow `Engine/Dev/USD-PERFORMANCE-PLAN.md`:** GPU-VBO viewport + frustum culling, compiled MSVC USD helper, parallel/async load, persistent Cycles sync, retained/dirty SceneGraph. **Milestone 1 DONE** (AABB proxy removed, retained VBO) and **milestone 2 DONE 2026-12-07**: `usdhelper_native.exe` 0.3.0 links the wheel's `usd_ms.dll` for static mesh scenes (hierarchy/transforms/materials/UVs/vertex colors/cameras/lights) and exits 3 for instancers, curves, skinning or animation so `ReadGeo` falls back to the Python helper. Verified: `usd_read_test` 18/18 (native static legs, Python anim fallback), MooreLane `4004MooreLane_Assembly.usda` (10,417,179 verts / 707 meshes) and `Kitchen_set.usd` `.usdarc` byte-identical native vs Python and loaded through Natron via the native helper, classroom/city/humanfemale correctly exit 3 (curves/skinning/PointInstancer), `usd_camlight_test` DONE_OK. **Milestone 3 partial DONE 2026-12-07:** neutral-archive mesh decode runs on a thread pool (up to 8 workers, GUI progress pumped, cancel stops new work); helper wait + parse already release the node mutex and pump the GUI, so the UI is responsive and Cancel works. Measured MooreLane cold open ~2.6 s (native helper ~2.0 s + parse ~0.6 s), reload ~0.9 s with a cached `.usdarc`; `NATRON_DEBUG_GEOIO_ENTRIES` now gates the per-entry dump that used to add ~35 s when stderr was redirected. A true non-blocking node load is deferred until the 922 MB intermediate write is removed. **REMAINING: persistent Cycles sync, retained/dirty SceneGraph.** Research summary of Blender (C++ pxr + parallel data loop + BlenderSync geometry_map + persistent data), Gaffer (deferred Contexts, IECoreGL VBO, async viewer, USD extentsHints) and Hydra (render index, dirty bits, instancing).
- [x] **[PERF 2026-12-06] MooreLane UI responsiveness (open/frame-change/viewport).** `4004MooreLane_Assembly.usda` (10.4M verts / 10.6M faces / 707 meshes, all left-handed) blocked the UI for minutes and was unusable on the timeline. Fixes: helper NumPy fast path (pxr Vt arrays zero-copy, vectorized left-handed winding, array-based buffers) 129s -> ~5s; `.usdarc` reuse keyed by source+helper version (cold load ~6s, reload ~0.6s); multi-emit no longer bakes 10.4M verts per frame; SceneGraph caches local AABBs (no full-vertex scan per paint); lazy/budgeted edge build; 3D viewport compact retained VBO fast path above 2.5M tris (real geometry, AABB proxy removed); cancellable progress with GUI event pumping for the helper and neutral parse. Parity (classroom/kitchen/humanfemale/city) unchanged.
- [x] **[MATERIAL 2026-12-05] USD primvar-driven base color (`displayColor`) + base-color factor × texture.** HumanFemale's hair/iris/pupil `UsdPreviewSurface` diffuseColor connects to a `UsdPrimvarReader_float3` (`varname="displayColor"`), which Natron ignored (hair rendered white, EV +0.9…+1.4). The USD reader now imports `primvars:displayColor` into `MeshData.vertexColors` (per corner, all interpolations) and sets `GeoImportMaterial::baseColorFromVertexColor`; `CyclesRenderer` binds the mesh's `geo_face_color` attribute to Base Color, matching Blender's ATTRIBUTE node. `MeshData::vertexColorsAreMaterial` separates these primvar colors from merged-mode baked part colors so node materials are not tinted by displayColor. Also implemented base-color **factor × texture** (VectorMath multiply) for file materials with a non-white scalar (glTF baseColorFactor / FBX map value / USD diffuseColor tint). Also honours the explicit UsdUVTexture **output channel** (`outputs:r/g/b`) for roughness/metallic instead of always assuming glTF's G/B packing (`GeoImportMaterial::roughnessMapChannel`/`metallicMapChannel` → `MaterialProvider` getters → `separateColorChannelName`). Verified: humanfemale rig **EV +0.88/+1.41/+1.44 → +0.02/+0.10/+0.11**, PSNR **69–71 → 93–96 dB** (hair now reddish); kitchen/fullscene/classroom unchanged. The classroom authored depth residual was diagnosed as unsupported **`UsdGeom.BasisCurves`** (112 CURVES objects; the near right-edge surface is `Cylinder_000.019` [CURVES], confirmed with a Blender object-index pass), not subdivision — OpenUSD work. Remaining material parity: multi-texture remaps and primvars beyond displayColor (OpenUSD/deeper UsdShade).
- [x] **[CAMERA 2026-12-05] Camera3D lens shift + sensor fit (USD camera parity).** Added `lensShiftX`/`lensShiftY` (normalized to the H/V aperture, matching Blender `shift_x/shift_y`) and a `Sensor Fit` choice (Independent/Horizontal/Vertical). `CameraProvider` exposes the shift; `CameraMath::composeProjectionMatrix` applies the off-centre frustum terms; Cycles viewplane, ScanlineRender (main + motion-blur samples + previous-frame velocity), the 3D viewport, Project3D, UVProject and SplatRender all honour it. USD cameras import `horizontalApertureOffset`/`verticalApertureOffset` as `offset/aperture` and set `sensorFit=Horizontal` (Blender's importer); imported cameras keep their authored apertures (sensor fit only derives on an explicit user choice, so knob-value parity is preserved). Verified with `calib_shift`/`calib_shift_cube` (a shifted camera places a marker at the same screen position in Blender and Natron); classroom authored/humanfemale unchanged; `usd_camlight_test` DONE_OK.
- [x] **[RENDERER 2026-12-05] Cycles light bridge: linear `E ∝ I`, UsdLux radiance semantics, point size + sun angle fixed.** `CyclesRenderer` no longer sets BOTH `ccl::Light::strength` and the emission-shader strength (that made irradiance quadratic in intensity and squared the colour); the light strength carries `colour * intensity * 2^exposure * (π for point/spot/area, 4 for distant)` and the emitter shader is white at unit strength, matching Blender's Cycles exporter. Lights now `set_normalize(false)` (UsdLux schema default) so point radius and RectLight area scale total power like Blender, and Point/Spot use `set_is_sphere(false)` (Blender's `use_soft_falloff` maps to the ad-hoc oriented-disk model — this removed the authored-classroom over-brightening). Distant lights finally set `Light::angle` and store `2 * inputs:angle` (Blender's USD importer treats the authored angle as a radius; sun energy is `E ∝ angle²`); `Light3D` `spotAngle` min lowered to 0.01° so sun-like 0.526° is not clamped. The USD import's sqrt/radius/area pre-compensation, the `UsdConvention`/`blenderConventionUsd` workaround, and its knob were deleted; raw USD intensity/exposure now map directly. Verified with the Blender USD parity harness (draft 320 px / 8 spp): all `calib*` EV within 0.03 stops (distant 0.526°/1°/10°, distance 1000, SphereLight radii 0.08/0.18/0.5 + near-field, RectLight 3 sizes) and the authored classroom EV **+5.43 → +0.02** (was +3.2 after the radius fudge). Smoke tests `usd_read_test` 18/18, `usd_camlight_test`, `usd_rebuildmaterials_test` DONE_OK. NOTE: native Light3D intensity now uses the standard radiance scale (not the old arbitrary ×10 + quadratic bridge), so old hand-lit Cycles scenes may need re-balancing.

- [x] **[TOP PRIORITY] ReadGeo file-open dialog must filter to loadable geometry extensions only.** IMPLEMENTED 2026-11-30: added `KnobFile::setFileExtensions/getFileExtensions`; `KnobGuiFile::open_file` now prefers that per-knob list; ReadGeo fills it from `readGeoInputFileExtensions()` (obj/fbx/glb/gltf + usd/usda/usdc/usdz under `NATRON_HAVE_USD` + abc under `NATRON_HAVE_ALEMBIC`), so the selector no longer offers image formats. `build`, `06-install` and `07-verify` green; USD smoke test still DONE_OK. GUI eyeball of the selector and the sweep of other geometry/file knobs remain as follow-ups. Today the File knob uses `setAsInputImage()`, so `KnobGuiFile::open_file` asks `AppManager::getSupportedReaderFileFormats()` and the selector offers image formats (jpg/exr/…) that ReadGeo cannot load. Target list: `.obj`, `.fbx`, `.glb`, `.gltf`, `.usd`, `.usda`, `.usdc`, `.usdz`, plus `.abc` only when built with `NATRON_HAVE_ALEMBIC` (this build loads it) and the USD group only when `NATRON_HAVE_USD`. Planned shape: add a per-knob extension-filter property on `KnobFile` (exposed through `KnobGuiFile`) and have ReadGeo populate it from the same extension dispatch used by `loadGeoFromFile` / `GeoArchiveRuntime::loadFile`, so the selector can never drift from what actually loads. Keep an “All files (*)” entry and the Sequence/Gather mode; the SequenceFileDialog uses bare suffixes (`*.%1`), so `usd*` must be expanded into the four concrete extensions unless the dialog grows glob support. Acceptance: single + multi modes, normal and Sequence dialogs show exactly those extensions (no image filters), and choosing any listed extension still loads as before. Also sweep other geometry/file knobs that currently reuse the generic input-image filter.
- [ ] **[LOW PRIORITY] Study folding ReadSplats capabilities into ReadGeo.** There is already a `ReadSplats` node (`fr.inria.built-in.ReadSplats`, 2026-11-14) with `.ply` 3DGS (position/opacity/scale/rotation/SH colour), `.splat`, `.spz` v1-3 (v4/zstd refused, `.ksplat` unsupported) and plain point-cloud `.ply`, plus `SplatData` and the `SplatRender` consumer. Study whether ReadGeo should also accept these splat/point formats (shared `SplatData` provider or a unified geometry+splat payload), how SceneGraph/Scene3D/SplatRender would consume them, what the Object/material/UV semantics become (splats have no faces), and whether the File filter above should include them. Research only until scoped; do not merge implementations blindly.

- [ ] **VR / 360 feature family (CaraVR-inspired) — viewport + group + tools DONE 2026-11-07; writer metadata REMAINING.** Viewport 5a/5b done (Viewer VR pane, parity pass `ccdde305a`; label rolled back from the parity pass's "VR Viewer" on user request 2026-11-07); `VR` group + vr_grouping_3.png icon in the toolbox done; **six VR tool nodes done** (`Engine/Dev/VR/`: Blur VR / Sharpen VR / Glow VR / ExpoGlow VR / DepthBlur VR / LightWrap VR over the shared seam-safe `VRFilterCore` — horizontal wrap across the 0/360 seam, pole clamp, latitude-compensated sigma; slice-composited depth blur with auto depth-channel detection; Fusion-style exponential-glow pyramid; full details in `VR_PLAN.md` Part 2/3 DELIVERED). **Seventh tool node 2026-11-15: ChromaticAberration VR** (user request — the Nukepedia "More Chromatic Aberration" gizmo adapted to latlong: per-channel radial Aberration + Shift + Rotation around a Center with R/G/B multipliers, radial Falloff Start/End ramp as the godrays analog, per-channel Blur; new shared `VRFilterCore::wrapBilinearSample`, wrap-bilinear x / pole-clamp y / latitude-compensated horizontal offsets; see NODE_REGISTRY.md). Verified by `tools/vr-tests/run_vr_check.sh` (12/12, DONE_OK: wrap continuity at the seam for latComp on/off, seam blob == mid blob, sharpen overshoot, glow/expoglow threshold isolation + halo, depth-driven near/far peaks, light-wrap edge band). REMAINING: 4a WriteFFmpeg MP4/MOV GSpherical XMP (spike: XMP udta tag vs native sv3d side data on ffmpeg 8.1.2, acceptance = ffprobe side data) + 4b WriteOIIO GPano per-frame (EXR attributes + XMP for JPEG/PNG/TIFF, OIIO 3.1.15 tiffutils encode_xmp path; spike included) — the plain Write node surfaces both pages by extension (WriteNode.cpp:900–909). STAYS: SphericalTransform untouched (it is the projection core). Future work (parked): stitching/solver/tracking class (C_CameraSolver/C_Stitcher/C_GenerateMap/C_STMap/C_Tracker analogs), optional validate-only IngestVRMetaData node (no graph metadata transport — that is why the knobs sit on the writers). VR tool iteration backlog (user GUI pass pending): latitude-comp max-stretch cap tuning, GPU path for the big-sigma blurs (wgpu compute like DefocusGpu), stereo-aware glow/blur (disparity-matched per-eye). **MERGED 2026-11-08 (PR #7 -> `a32520b33`, merged by the contributor). Windows verification 2026-11-08: dev build rebuilt, `tools/vr-tests/run_vr_check.sh` 12/12 DONE_OK, scripted GUI smoke (all seven VR nodes create, the Viewer VR pane opens bound to its Read and paints the equirect), wiki node list regenerated. USER GUI PASS DONE 2026-11-11 (Viewer VR pane + VR nodes, "looks good").**
- [x] **Open user-reported issues (2026-10-29 status review)** — four items from the user's bug list, all resolved 2026-10-29 (items 1/4 user-confirmed): (1) **Material tab controls inert in one-mesh mode for material-bearing files — FIXED** (`getMergedMaterialProvider` now returns `RGMergedSlotMaterialAdapter`: the file material's maps with the node's knob scalars layered over LIVE once the mirror diverges from `activeFileMaterial()`; default state stays file-faithful because the mirror is seeded from the file). Two follow-ups from user GUI testing, both fixed: the FIRST cut keyed the diffuse-texture getter off the scalar divergence — a roughness drag painted every slot with the active part's texture ("dragging anything breaks textures"); the texture now keys off its own check (`textureKnobsOverrideActive`/`materialTextureMatchesFile`), scalars off theirs (`materialScalarsMatchFileAt`). And the pre-existing first-load seed gap: on a fresh instance `loadedFilePath` is empty so `replacingFile` was false and `materialKnobsMatchFile` failed against factory knobs → the mirror NEVER seeded on the first load (regression from the 10-28 snap-back fix `e4970f1f8`); the seed rule now also fires when `materialKnobsAtDefaults()`. Verify (`out/matknob/`): default single-mesh render SHA-identical to the pre-fix build AND to multi-emit (`1558c783dbe8cbc5`), roughness 0.2 changes shading only (`cd8d728e`) — vs the broken build's all-one-texture render (`92d9cbcb`, mean 25.7); multi-emit ignores the knobs (multi default == multi rough02). Probe: `tools/geoio-tests/probe_matknobs.py` (PNG IEND wait + exit snapshot — the interpreter-mode exit render races teardown and truncates the output ~50% of runs). (2) **Scene3D / Material3D nodes elongated** — upstream niikl decision (`0cf69fc4e`, 10-13, via the 10-27 rebase), user accepted: keep as set upstream. (3) **Re-build Materials button undersized — FIXED** (text KnobButtons with labels > 12 chars take an Expanding/Fixed size policy in `KnobGuiButton::createWidget`; user GUI eyeball pending). (4) **abc sequences + single abc start frame vs obj/fbx — RESOLVED 2026-10-29 (user attribution: the failing tests had been run on different sims)**. Could not be reproduced on the current build anyway — two sweeps: 24-render format sweep (`probe_seqstart.py`, `out/seqstart/`) over `abc_seq`/`fbx_seq`/`obj_seq` + stitched `liquid.abc` × timeline frames 1/2/25/26 in BOTH modes, then the user's exact two-node repro (`probe_twonodes.py`, `out/twonodes/`): ONE scene, node A = `liquid.abc` (translateX -2) vs node B = `fbx_seq/liquid_#####.fbx` (+2), renders at f2/f3/f25/f49/f50 — left/right halves carry the SAME sample every frame (ratios 0.995-1.002), at project fps 25 AND 24. All sources in lockstep; the 10-26 renumbering (`b47e4d318`) holds. Reopen only if a mismatch ever reappears with identical fixtures on both nodes.
- [ ] **CRASH on opening cobra-concept.glb** — **ON HOLD (user decision 2026-10-29 — do not pick up until told)**. User report: Natron crashed when opening `tools/geoio-tests/assets/cobra-concept.glb` (84.5 MB glTF; `.glm` side folder present from 10-21) — reported conditions: Cycles + ScanlineRender + 3D viewport active at the time. ONE occurrence so far (not reliably reproduced; hence the hold). No crash log/dump captured (checked `%LOCALAPPDATA%\Natron` — nothing). Distinct from the 10-26 bugset #2 findings on the same asset (toggle drift / merged shading — both fixed 2026-10-26): this is a LOAD-TIME crash. When unparked: first step is a headless load probe in both modes with `NATRON_DEBUG_GEOIO=1`, one render per process (`bg3x_oneshot.py` pattern), watching the `[GEOIO]` archive walk — note the 84.5 MB / many-entry asset stresses the cgltf buffer-view + embedded-image staging path (`loadGltfArchiveImport`).
- [ ] **Re-verify the 2026-10-25 evening bug-set renders under the FIXED build** (the session died before this): yesterday's `bug1`/`bug2`/`bug5` PNGs in `tools/geoio-tests/out/bugset/` predate the final 21:43 rebuild + staging, so their single-vs-multi verdicts are stale. Re-run `readgeo_bugset_repro.py` legs ONE RENDER PER PROCESS (`%TEMP%\opencode\bg3x_oneshot.py` pattern) with `frameRange` pinned — the 2026-10-26 recheck proved the same-session pair goes byte-identical (stale re-render, TODO (f)) and unpinned runs capture mid-write debris frames. ~~Merged per-face materials themselves ARE verified~~ — SUPERSEDED 2026-10-26: the merged single-mesh path had a REAL shader-slot bug (next entry), now fixed; the 12:19 battery run passes all legs with single==multi lit counts. UPDATE 2026-10-26 14:25: bug1 FIXED+GUI-confirmed, bug2 FIXED (entry below), bug3 fixed (user-checked), battery all green (bug1 5597==5597, bug2 3743==3743, bug3 11001/11001/10994). UPDATE 2026-10-26 14:45: bug5 FIXED too (entry below) — battery all green incl. bug5 32400==32400. UPDATE 2026-10-26 15:00: bug4 follow-up DONE (`af3394fe2`) — NodeSettingsPanel gates the Archive Contents tree on `ReadGeo::isMultiEmit()` (same rule SceneGraph uses), so single-mesh mode no longer shows the dead hierarchy; check runs at panel construction (reopen the panel after flipping the knob). ~~GUI pass pending. REMAINING: final GUI pass over all fixes.~~ SUPERSEDED 2026-10-26 15:30 (user report): the construction-time gate hid the tree in BOTH modes (the panel stays alive across knob toggles) — replaced by live visibility inside ArchiveTreeWidget (`99a694c6b`): `updateModeVisibility()` runs at construction + on every `archiveReloaded()` (a mode flip re-loads the file and emits it), tree appears/disappears live; refresh/Refresh-button skip their rebuild while hidden.

- [x] **ReadGeo: scale/orientation drift between single-mesh and multi-mesh modes after toggling Output Single Mesh** — FIXED 2026-10-26 (headless-verified, all toggle states byte-identical). The REAL bugset #2/#5 core (user clarification 2026-10-26: the brightness findings were secondary; the complaint was scale/orientation mismatch that only appears after sequential mode toggles, never on fresh load). Mechanism: `GeoArchiveRuntime::bakeMeshWorld` (multi-emit's Bake Transforms knob, ReadGeo.cpp loadArchiveGeo) makes `ensureFrameState`'s post-pass bake each mesh payload through its entry world matrix (ReadGeoImport.cpp), and the multi emitters then attach identity locals. The single-mesh MERGED path instead applies `worldMatrixAt` itself (`geoBuildSceneMeshCore` — unconditional, "merged mode always bakes"). But `GeoArchiveRuntime::clear()` did not reset the flag and `loadSceneGeo` never set it: single→multi→single left `bakeMeshWorld=true` behind, so the next single-mesh eval served world-space payloads AND the merge multiplied `worldMatrixAt` again — the file's root transform applied TWICE (cobra-concept.glb: 90° orientation flip, `[GEOIO] src v0` Y-up vs Z-up between states; a scaled root would scale quadratically). Fixes (`8b646be5e`): `clear()` resets `bakeMeshWorld=false`; `loadSceneGeo` pins it false explicitly; `buildSceneSeqFrame` no longer enables the post-pass on its throwaway frame runtime (it also feeds only `geoBuildSceneMeshCore` — knob default ON double-applied there too). Verified: toggle probe (1,0,1,0,1) on cobra-concept.glb — all five renders byte-identical; battery green (bug1 5597==5597, bug2 3743==3743, bug5 32400==32400, bug3 11001/11001/10994). Probe: `%TEMP%\opencode\bg_toggle_probe.py` (`BG3X_TOGGLE_STATES` csv).

- [x] **ReadGeo mode parity: bbox, pivots, sequence frame mapping** — FIXED 2026-10-26 (headless-verified to pixel equality). (1) The single-mesh node pivoted at the world origin while multi-emit pivoted at the content bbox centre — gizmo and transforms differed per mode; the regular SceneGraph/ScanlineRender branches now honor the same rotationPivot knob (bbox centre default) composing T(pv)·TRS·T(−pv), and Group3D gained the same knob with a SceneGraph pivot pass (rebuilt-materials trees pivot like the multi root). (2) The single-mesh node now draws the real-bounds dashed box (same showBBox knob; showBBox/rotationPivot/frameOffset un-hidden in single mode). (3) Sequences mapped filename numbers 1:1 onto the timeline (RealFlow exports starting at 00002 began at frame 2, 0-based at 0) — evaluation is renumbered so the FIRST file shows at frame 1 like a single animated file (`GeoSequenceInfo::evalFrame`); frameOffset shifts the mapping and now affects single-file abc too. Fixed in `b47e4d318`. Verified: rotateY=30 pixel-identical single/multi (cobra, deepchain, liquid, Group3D-vs-direct), seq frame 1 byte-identical to single-file frame 1, battery green.

- [x] **ReadGeo single/multi mode parity: deep-chain placement, no-material brightness, single-material file shading** — FIXED 2026-10-26 (headless-verified to exact pixel equality). Three mismatches when toggling Output Single Mesh: (1) single-mesh abc read only the DIRECT parent xform while multi-emit composes the whole ancestor chain — deep hierarchies (RealFlow root transforms) landed differently per mode, repro cube under two offset empties rendered out of frame in single; `loadAlembicGeo`/`buildAbcSeqFrame` now compose the full chain (`composeAbcXformChain`, levels sampled nearest the parent sample's time). (2) Multi-emit fell back to hardcoded 0.7 grey when a file had no materials vs single's Base Color knob (0.8) — liquid.abc rendered ~6% darker per mode; multi getters now fall through to the knobs. (3) One-material files: single baked no face colors (>1-distinct rule) and Cycles shaded the knob-mirror instead of the file material — viewport grey vs material color per mode; face colors now bake at >=1 distinct material and CyclesRenderer takes the per-slot file-material path at >=1 slots. Fixed in `bce4eeb58`. Verified pixel-identical single-vs-multi: deepchain (was missing in single), liquid f25 (was darker + noisy), Avocado/BoxTextured (textured), vertanim (shallow, unchanged); battery green with identical counts.

- [x] **ReadGeo multi-emit: growing-topology single-file .abc plays only the start frame** — FIXED 2026-10-26 (headless-verified). RealFlow stitched exports (liquid.abc: 814 → 127871 verts over 49 samples) animated in single-mesh mode but multi-emit ("Output Single Mesh" OFF) showed a static start frame: `rgAbcWalkObject`'s vertex pre-load silently dropped every sample whose vertex count differed from sample 0, so the engine served the static sample-0 payload forever. Fixed in `ba7beb5bc`: a parse-time peek pass picks the animation model — constant topology keeps the in-place interpolation path; varying topology stores a full standalone payload per sample (`RgAbcEntry::varyingSamples`) served nearest-sample by `rgAbcMeshAt` (same model as the single-mesh `abcVaryingSamples` pre-load). `rgAbcReadPolyMeshSample0` was also routed through `readMeshArrays` + the guarded UV expansion (it duplicated the old unguarded edge builder + raw `getExpanded`), and Reverse Normals flips every varying sample. Verified: liquid.abc multi frames 1/10/25/40 render distinct, Blender shape-key abc (constant topology) animates through the restructured path, battery green.

- [x] **ReadGeo: loading a RealFlow single-file .abc (liquid.abc) crashes Natron** — FIXED 2026-10-26 (headless-verified 8/8). RealFlow stitched-mesh exports grow the topology every sample (814 → 127871 verts over 49 samples); the varying-topology pre-load in `loadAlembicGeo` served malformed samples unguarded: `readMeshArrays`' edge builder accumulated `idxOffset` from raw faceCounts with no bounds checks (inconsistent sample → reads past the mmap'd Ogawa arrays, bogus edges, unbounded growth — crashed runs thrashed ~20 s then died with 0xC0000005, ~1 run in 2), and the per-sample UV read used `IV2fGeomParam::getExpanded` which trusts the index array blindly. Fixed in `ec3f200e1`: guarded edge builder (same rules as `importBuildEdgeIndices`), `readAlembicUvParamSel` manual UV expansion with per-index bounds check (bad indices → (0,0)) used by the varying pre-load + reference PolyMesh/SubD reads, plus the `[RG-ABC2]` stage tracer (`NATRON_DEBUG_GEOIO`). Verified: liquid.abc frame 50 8/8 PASS, frame 1 + multi-emit PASS, battery green (lit counts unchanged).

- [x] **Cycles: UV-less meshes render as a single triangle + merged face colors double-apply the material color** — FIXED 2026-10-26 (headless-verified, pixel-identical). Bugset #5: `AnimatedMorphCube.glb` rendered an empty (transparent/white) frame in BOTH output modes. Two stacked causes: (1) the per-vertex-UV crash fix (`ab7ec9436`) added `if (!hasUV) break;` after each face's triangulation in `CyclesRenderer.cpp`'s mesh sync — meant to stop UV processing after a malformed per-vertex UV set was dropped, but it fires for every UV-less mesh and exits the face loop after the FIRST face, so the whole mesh reached Cycles as one triangle (`[Cycles GEO] tri=1` from 12 faces; `[Cycles SCENE] tris n=1`). The cube's single triangle was edge-on/invisible → fully transparent render. Fix: remove the break — the malformed case already breaks the inner loop and clears the UV set; remaining faces triangulate UV-less (`65dc14417`). (2) With the cube rendering again, single-mesh mode was ~1.7x darker than multi-emit: the merged mesh baked the part's file-material baseColor onto its face corners while the node-level knobs mirror the SAME material — the Cycles fallback shader applied the color twice (base 0.604 × baked 0.604; with no diffuse texture the face-color multiply connect actually lands, unlike the textured case where the "input already connected" guard drops it). Fix: `geoBuildSceneMeshCore` bakes face colors only when the merged build spans >1 distinct file material; the single-part branch never bakes (`6c41383bc`). Multi-material files keep the previous behavior exactly. Verified: morph cube single vs multi pixel-identical (max channel diff 0, lit 32400==32400 was 0/0); battery all green (bug1/bug2/bug3 unchanged).

- [x] **Single-mesh mode ignores the file material's PBR maps (MR/normal/opacity) — merged render darker than multi-emit** — FIXED 2026-10-26 (headless-verified, pixel-identical). Symptom (bugset #2): `cobra-concept.glb` in Output Single Mesh mode rendered ~2x darker than multi-emit with crushed highlights (mean luma 3.54 vs 6.37, AOV max 0.17 vs 3.65); texture aligned correctly in both. Root cause: the merged path builds its Cycles shader from ReadGeo's node-level MaterialProvider, whose map getters (`getMaterialNormalMapFile`/`RoughnessMapFile`/`MetallicMapFile`/`OpacityMapFile`) all inherited the base-class empty defaults — the glTF material's metallicRoughness texture (per-texel rough/metal) and normal map were silently dropped and shading fell back to the scalar knob factors (rough=1, metal=1 = full-rough metal), while multi-emit entries read the same `GeoImportMaterial` through the entry adapter and wired every map. The knob mirror (`applyImportedMaterialKnobs`) only carries scalars + the diffuse path, and the `[CYCMAT]` print doesn't show maps — so the logs looked identical while the shaders differed. Decisive experiment: `NATRON_CYCLES_NOTEX` A/B — flat renders also differ massively (single max 1.42 vs multi max 22.98), proving the divergence is the map wiring, not the diffuse texture/UVs/geometry (NOTEX also killed a false lead: the merged shader's `geo_face_color` multiply connect is dropped by Cycles' "input already connected" guard — stock `ShaderGraph::connect` DROPS the new link — but that dead multiply is brightness-neutral for white baked colors; `NATRON_GEOIO_NO_VCOL` A/B confirmed no visual effect). Fix: `ReadGeo::activeFileMaterial()` resolves the same file material the load-time knob mirror used (selected part's material via `objectPath`, else first part carrying one) and the four map getters serve it, matching the entry adapter incl. the `ormMetallicEnabled` MR-blue rule (ReadGeo.cpp after `getMaterialTextureFile`, ReadGeo.h MaterialProvider block). Files without maps unaffected (paths stay empty). Verified: cobra single vs multi now pixel-identical (max channel diff 0 across 2073600 px); `readgeo_bugset_repro.py` battery all green (bug1 5597==5597 unchanged, bug2 3743==3743 was 3246 vs 3743, bug3 unchanged). HARNESS GOTCHA: `bg3c_cobra.py`'s `BG3X_SINGLE` defaults to 1 when unset — unsetting the env silently renders single mode; always set `BG3X_SINGLE=0` explicitly for multi legs.

- [x] **Merged single-mesh Cycles render: one texture on every part** — FIXED 2026-10-26 (headless-verified, battery green). Symptom: in Output Single Mesh mode the mixamo.fbx character rendered the Shoes texture on shins/shorts/torso/hands (everything except the shoes themselves); multi-emit mode and every per-part solo render were correct. Diagnosis trail (all layers proven correct until the last one): merged MeshData UVs/faceMaterials correct (`[GEOIO]` per-part srcCorners==srcUvSlots), render-time slot histogram + faceRanges correct, used_shaders = 7 distinct Shader* in the right order, per-triangle `merged_triSlot` correct (hist 1:6494 2:4362 3:4510 4:4666 5:15058 6:106). Root cause: **`Node::set_used_shaders()` STEALS the caller's `ccl::array`** (`Node::set_if_different` → `array::steal_data`, cycles/src/graph/node.cpp:896 — stock Cycles behavior; upstream callers never touch the array afterwards), so the merged path's post-call re-check `if ((int)merged_used_shaders.size() > 1)` in `syncSceneWithCamera` saw 0 and fell into the hardcoded-shader-0 fallback `add_triangle(..., 0, ...)` loop — all 35196 triangles bound to slot 0 (the fallback material, which carries the Shoes knobs; the shoes looked "correct" by accident). Solo mode never re-reads its array after the call, hence immune. Fix: capture `mergedUsedCount` BEFORE `set_used_shaders` and gate the per-triangle add loop on that (CyclesRenderer.cpp ~2981/3004). Debug instrumentation added (all `NATRON_DEBUG_SC`-gated): `[CYCSLOT]` slot/used_shaders/pointer prints, MGAT faceRanges, shader-array read-back (size/nonZero/first12), fallback-path note. Verified: `readgeo_bugset_repro.py` all legs ok, bug1_single lit=5597 == bug1_multi lit=5597, render shows skin shins + correct sneakers (`out/bugset/bug1_mixamo_fbx_single_f0001.png` @ 12:15). LESSON: any Cycles socket-array setter consumes (steals) the source array — never reuse it after the call.

Pruned 2026-10-13: finished items moved to **Done (2026)** at the end of this section with their dates. The long diagnostic notes of the fixed bugs live in git history (`git log -p -- Engine/Dev/TODO.md`).

### Waiting on a GUI test

- [ ] **Cryptomatte through the pass node (CyclesRenderPass / pass manager)** — wired 2026-11-04 with the CyclesRender work (Crypto* preview tokens, EXR filter, manifests via `reqBatch.outCryptoManifests`) but never rendered: tick the Crypto AOVs on a pass, render to EXR, check `exrheader` lists `cryptomatte/<id>/manifest` and a Cryptomatte node on a Read of the file decodes an object. CyclesRender itself is verified (encoder 16/16, Blender cross-check 2/2, user GUI passes for the decoder, custom layer, per-instance IDs and Hide Instanced Geo).
- [ ] **TEST the FastVolumeRender particle light** (quick commit 2026-09-17, NOT GUI-tested; PARKED by user 2026-10-18 — unrelated to the geo work, revisit when touching particles+volumes): Particle Light knobs + Particles As Lights / Max Particle Lights / Intensity / Range; the light budget went 8 → 128 for every scene, so also re-check an ordinary lit VDB/Volume3D scene renders as before. Test rig: emitter → solver → Scene3D beside a Volume3D haze, camera in front; compare with a Light3D point light in the same fog.
- [x] **Verify the two Cycles-render crash fixes in the GUI** (template 3D scene load repeated) — DONE 2026-10-18 by user: loads fine, no crashes. Covers `d070af460` (render-mutex race destroying the active renderer mid-render) and `2cd63abc8` (G1 copy-on-read against the in-place mesh mutation — the recurring template-load AV in `syncSceneWithCamera`).
- [x] **Per-part color pass (merged meshes)** — DONE 2026-10-18 by user: merged-file colors are visible in the 3D viewport and Cycles. **ScanlineRender renders merged meshes single-material (one flat color) — known limitation**, documented below (face-color GLSL plumbing not built there; per-part materials also absent).
- [ ] **GUI-test the new Preferences > 3D Viewport page** (built 2026-09-21, headless-verified compile only): each nav preset on the free camera AND while looking through an editable Camera3D; box select / point pick / gizmo drag under every preset; right-click Blast menu appears on a plain click and never after a nav drag; background gradient + grid colour apply live to every open 3D viewport and survive a restart; two 3D viewports at once (ImGuizmo file-static caveat); unclamped orbit over the top; Blender preset on the Linux AppImage under a WM that grabs Alt+drag. Not done from the plan: zoom-towards-cursor, gizmo size, point size, per-axis grid colours.
- [ ] **Test the 3D viewport mesh cache in the GUI** (COMMITTED + PUSHED 2026-10-15: 17f221c60; GUI-probe verified 925K tris 86.8 -> 18.6 ms/paint, same frame; user's first look: "pretty good update"): a 1.5M+ scan in Shaded / Shaded+Wire / Flat / Wireframe while orbiting; a Megascans asset (diffuse texture on the fast path); an animated Alembic + a deforming ReadGeo scrubbed (version stamp re-upload); Reverse Normals toggled; a Project3D / UVProject / MergeMat scene (still the old path, must look identical); two 3D viewports open at once; closing/reopening a viewport pane (context recreation). Then: fast navigate while dragging (skip wire / bbox over a triangle budget), projection layers on the buffer path, ParticleInstance prototypes through the cache.
- [ ] **Finish the Scatter3D + ParticleInstance GUI test** (COMMITTED + PUSHED 2026-10-15: 1b9950ab4 + 10b40d98a; first GUI pass done 2026-10-14: flat Card3D → Scatter3D → ParticleInstance with Cube3D/Sphere3D prototypes works in the 3D viewport and ScanlineRender. Fixes since the first build, all in the current dev exe: a vertical surface at the default Slope Limit 90 no longer rejects every sample (cos(90) float edge), Size min/max clamped ≥0, 3D-viewport bare-particle points now sized from the real projection (world-space diameter, like SLR/Cycles/the instancer; 512 px cap), new Scatter3D **Display Size** knob = viewport-only point multiplier). Still to check: ReadGeo terrain (or a Card3D laid flat) → Scatter3D → ParticleInstance with a Megascans ReadGeo+Material3D on geo A (Apply Prototype Transform on, so the loader's cm→m scale holds), Random Rotation y=360, Random Scale 0.7–1.3; check the textures come through in CyclesRender, ScanlineRender and the 3D viewport; Align to Normal on a slope (and Up Axis Z on a Blender export); Slope Limit 30 on a hill; a painted density map on Scatter3D.density (needs UVs on the terrain); Min Distance vs Count in the Info line; an archive and a GeoBuilder card as prototypes; an old project with cube/sphere instances still looks the same (prototype transforms are now applied — a prototype sitting away from the origin shifts its instances).
- [x] **Colour picker (2026-10-20)** — VERIFIED 2026-11-07 by a scripted GUI pass (Grade, selector popup: HSV button switches the stacked page 0 -> 1, V typed 2.5 -> knob `white` = (2.5, 2.5, 2.5), selector shows 2.5): open the picker on a Grade, click HSV — the page must switch; type V = 2.5 or R = 3 and confirm the knob takes the value and the dialog reopens showing it (not clamped to 1); triangle / hex still show the clamped colour.
- [x] **Gizmo Shift snapping + rounded knob values (2026-10-21, user GUI pass OK 2026-10-30)**: W/E/R gizmo drags with Shift held step by Preferences > 3D Viewport > Gizmo (0.5 units / 15 deg / 0.1 scale; 0 disables); release Shift mid-drag = free again; a parented child under a rotated Transform3D snaps in its own space; after any drag the Translate/Rotate/Scale knobs show at most 4 decimals (scale lands on 1.0 not 0.999997); undo after a snapped drag restores the start values; a long rotate drag without Shift does not visibly lag the handle (per-paint 1e-3 deg rounding).
- [x] **3D viewport orbit-around-selection no longer swings the view (2026-10-21, user GUI pass OK 2026-10-30)**: select a Card3D in the node graph, look somewhere else (pan away from it), Alt+LMB tumble — the view must NOT jump onto the card at press; it should rotate about the card (off-screen pivot is fine, like Maya) with the framing preserved. Also: a child under a rotated Transform3D / Group3D pivots at its drawn spot; Escape (deselect) then tumble pivots about the current look-target as before; unclamped orbit over the top with a selection (Preferences > 3D Viewport > Clamp vertical orbit off) stays continuous; pan / dolly unchanged. Preference off = old behaviour minus the jump.
- [ ] **GUI check of the LensDefocus GPU / Cycles Device / L-layout merge (2026-10-24, headless-verified)**: RB-2.6 b84b6d484 + Cycles fork 3a20cc0b1 (`complex_tools/zdefocus/MERGE.md`). Press **L** with nothing selected on `probes/out/CyclesDeepLayers.ntp` (whole graph laid out, shared inputs clean); open `probes/out/GPU_demo.ntp`: Device knobs on CyclesRender (Settings), CyclesRenderSettings (Render), RenderPass (Preview), LensDefocus / DeepDefocus (Quality), the "Render Settings" info line on CyclesRender_Settings; LensDefocus Device = GPU renders the same as CPU (headless: 15 probe pairs within 7.5e-6); CyclesRender Device = GPU in this CPU-only Cycles build falls back to CPU with a warning banner (amber); Deep Max Samples default is now 8 (old projects load as 8). Headless done: testbed 37/37 CPU + 37/37 GPU-compare (worst mean 1.3e-4), cycles_deep_check 3e-5 at DEEP_MAX 64 and 2.
- [ ] **GUI pass of the deep LensDefocus work (merged 2026-10-23, headless-verified only)**: the LensDefocus stack (`complex_tools/zdefocus/HANDOFF.md`, outside the repo) was fast-forwarded into RB-2.6 at 62d278bbb with the Cycles fork at 0bb878c59; sections 1-8 were user-approved in the GUI, sections 9-10 were not: LensDefocus **Use Deep Data** on a DeepRead / CyclesRender deep source (`probes/out/LensDefocus_deep_reveal.ntp`: the orange card blurs and the scene shows through its rim; DeepDefocus gives the same image), CyclesRender **Deep Layers** 2 (`probes/out/CyclesDeepLayers.ntp`: the checker stays straight under the sphere's rim), Cycles deep edge samples red / blue not purple, and CyclesRender Preview Mode deep output aligned with the flat image. Post-merge headless checks (HANDOFF section 4 items 5 / 8 / 10, sections 8-10 probes) all passed on the merged build, pixel-identical to the branch build.
- [ ] **ParticleInstance in a Scene3D through ScanlineRender (2026-10-21)**: the user's Scatter3D → ParticleInstance (mesh prototype) → Scene3D (+ Light3D) → ScanlineRender graph must show the instances like Cycles does (headless-verified with a cube prototype; check a ReadGeo / Megascans prototype with its material texture, and motion blur samples > 1).
- [x] **ScanlineRender concurrent renders (2026-10-21)** — FIXED 2026-11-05: two or three Write nodes on ScanlineRenders started together → one failed "Rendering Failed". Root cause (reproduced headless, deterministic with 3 renders and the default 2 contexts): the GL context pool runs in shared mode (`NATRON_RENDER_SHARED_CONTEXT`, GPUContextPool.h) and cycles the same contexts between renders; ScanlineRender attached its own context and made it current with `setContextCurrentNoRender()`, bypassing the `OSGLContextAttacher` ownership handshake, so the third render got a context another render held current (`wglMakeCurrent` ERROR_BUSY 170), every GL call failed and the framebuffer never completed. Now it uses the frame's own context (`ParallelRenderArgs::openGLContext`) through `OSGLContextAttacher` (waits for the owner), falls back to the pool only without frame args, steps the MSAA sample count down 8 → 4 → 2 → 1 → 0 when the driver refuses the framebuffer storage, and a total refusal / incomplete resolve FBO / no current context sets a persistent message with the GL status and error; `OSGLContext_win` prints the Win32 error when `wglMakeCurrent` fails. SECOND CAUSE (GUI only, 2026-11-07, FIXED): with the handshake in place a Write still failed on a random frame, always right after another Write finished: `wglMakeCurrent` Win32 error 2004 then 6, `GetObjectType(dc) == 0`, `WindowFromDC(dc) == NULL` = the context's DC was gone. The pool creates contexts lazily on whichever render thread asks first, and `OSGLContext_win` created the hidden CS_OWNDC window and called `GetDC` on that thread. Win32 facts (verified with a standalone probe, scratch wgltest/dctest.cpp): a window is destroyed when its creating thread exits; `GetDC` on a CS_OWNDC window returns the private DC only from the creating thread, from any other thread it returns a COMMON DC, and a common DC is released when the thread that obtained it exits. Natron's render threads are per-render QThreads that quit when the Write finishes (`stopRenderThreads`), so the first Write to finish killed the shared contexts' DCs under the others. Never headless (all renders end together), not in a scripted GUI render of equal-length Writes, only when Writes finish at different times (user's F5 flow; reproduced with scripted Render All + auto-OK). Fix: `GLWindowOwner` (OSGLContext_win.cpp) creates the hidden window AND takes its private DC on one process-lifetime thread, destroys it there too; NV affinity DCs are created there as well. Not the NVIDIA threaded-optimization transient (probe showed thread exit with GL history is harmless; a 20 x 10 ms `wglMakeCurrent` retry stays as a safety net). Diagnostics kept: a final make-current failure prints holder thread, this thread's current context, DC type/window/transform; a failed Write always prints `[Render] <node>: render failed around frame N: <why>` and `[Render] <node> frame t: the render action failed` naming the node (the GUI used to show a bare "Failed"); ScanlineRender's silent exits say so too; `NATRON_DEBUG_GLCTX=1` traces context creation and the handshake. Side finding: un-padded Write file names (same file every frame) occasionally fail in the OIIO encoder mid-sequence (internalEncoderNode "render action failed"), a test artifact, not seen with `####` names. Headless: tools/scanline-tests/run_concurrent_check.sh (three 4096x2160 High-AA all-AOV ScanlineRender Writes rendered at once; all three must write). GUI: start three Writes together from the Progress panel.
- [x] **Crop Reformat (2026-10-20)** — VERIFIED 2026-11-07 (scripted GUI: CheckerBoard -> Crop bottomLeft 100,80 size 640x360 Reformat on -> `getOutputFormat()` = 0,0,640,360 with the project at HD; Extent Default not checked): Crop with Extent Size + Reformat ticked → the viewer's format / a downstream Write must be the crop size, not the project format; also with Extent Default (input region). Needs the rebuilt Misc.ofx in the dev plugin folder (installed 2026-10-20).
- [x] **Many-input arrow length (2026-10-20)** — VERIFIED 2026-11-07 (node-graph screenshot: Material3D's 7 and Group3D's 8 + axis arrows fan from the top edge, labels alternate two rows and read; Group3D's Input 1 / Input 3 labels are crossed by a neighbouring arrow, cosmetic): Group3D / Material3D disconnected arrows now 1.5x instead of 2.5x — check the labels still read as two rows.
- [ ] **Test Transform3D + the Group3D axis input in the GUI** (built 2026-10-19, headless-verified in Cycles; PIVOT PART VERIFIED 2026-11-07 by scripted 3D-viewport screenshots: Cube3D -> Transform3D pivotX 4, the gizmo handle sits 4 units from the cube on the pivot and rotateY 90 swings the cube around it while the handle stays; the axis input / Scene3D / ScanlineRender / Cycles parts below are still open): Cube3D → Transform3D (translate / rotate with a Pivot — the gizmo handle should sit on the pivot and rotation turn around it) → Scene3D in the 3D viewport, ScanlineRender and Cycles; a ReadAlembicTransform on the axis input driving a ReadGeo; Transform3D → Transform3D chains (axis) for a hierarchy; a Camera3D on axis (keyed position only — Motion-page handheld / push-in are NOT read); an old project with a Group3D still loads with its transform where it was (page retitled "Transform"); **a Light3D under a Transform3D** lights from the moved position in ScanlineRender, Cycles and FastVolumeRender (spot / area orientation too), and a dome under a rotated group spins its HDRI; **a Camera3D under a Transform3D** renders from the moved position in ScanlineRender and Cycles, projects from it as a Project3D projector, and the viewport look-through matches (orbit / pan of a grouped camera is a known gap: writes knobs as if ungrouped); **group marker** = dashed orange box around the children (world space) + pivot cross + small origin tripod; the box must wrap the sphere wherever it is, nested groups and an archive included, and a parented child must be clickable where it is drawn; **Move Pivot to Centroid / Move Centroid to Origin** on a translated cube, a nested Transform3D and an Alembic archive (pivot lands on the object, origin button parks it at 0 and turns Enable Transform on; pressing with nothing connected shows the warning); **the gizmo now sits on the parented object** — drag a cube that is under a rotated Transform3D / Group3D and under an axis, check the knobs come back sane and the object follows the handle; **ScanlineRender** now renders geometry under a Group3D / Transform3D (it never did before) — compare with the viewport and Cycles; a Blender / Maya **Alembic with a rotated or scaled parent xform** now lands where the DCC had it in the viewport and Cycles (it used to be composed in reverse; ScanlineRender was already right), re-check any existing archive project that relied on a group/parent rotation.
- [x] **Test ContentFill in the GUI** (2026-10-14, a6b59c73e, headless-verified): Roto over an object on texture (foliage, brick, gravel) and on the bridge-pillar plate; a Sample mask (the grids) on the part to borrow from; Patch Size 7 vs 13; Grow / Feather; Search Radius vs render time on a 4K plate.
- [x] **Test PatchFill in the GUI** (built + headless-verified 2026-10-13, commits 360aa15fa + Detail tab): Roto → PatchFill.Mask over an HDRI with a light; Grow Mask past the halo; Fill / Matte / Detail outputs; a shape touching the image border; Lattice 8x8 vs 64x64; Detail Amount 1 with Band on a textured wall (Stamp Size vs the texture's feature size, Rotation Variation 0 on brick), Nearest on a grainy plate, Region on a clean patch, a grain plate on the Detail input.

### Reports and parked work

- [ ] **Cryptomatte per-point IDs for Scatter3D rendered as points / hair** (noted 2026-11-04, not planned): the per-instance IDs cover ParticleInstance meshes only; bare points and hair strands from one Scatter3D stay one object ID because Cycles assigns IDs per object and a per-point ID would need a kernel attribute. Pick up only if someone asks for it.
- [ ] **Camera3D keyframes land on the wrong frame** (user report 2026-09-08: keys set for f300 ended up on f50; unreproduced, deferred at the user's request — needs a repro: which knob, set via panel or viewport gizmo, timeline vs project frame range, autokey state).
- [ ] **GeoBuilder slice 2 — bake** (PARKED by user 2026-10-18 — never intentionally planned): write a placed grid card out as OBJ → ReadGeo, and a one-button Project3D + FrameHold projection setup on the card. Slices 3–4 = vertex editing / multi-frame alignment. The card is already a usable mesh everywhere ReadGeo is.
- [ ] DeepExpression 2.0 follow-up polish (2026-07-25): iterate on the Nuke-style expression node after first day of use
- [ ] Refine the particle template presets (Sparks / Jet Exhaust / Heat Distortion / Rain — values are a first pass, 2026-07-25)
- [ ] Fill the Project3D / Deep / HDRI template categories (placeholders in the menu; candidate list in session notes — projection patch rig, DCM comp starter, Blast cleanup rig, look-dev spheres, HDRI backplate starter)

### Engineering

- [ ] Particle audit fixes (2026-07-24 audit, details local in PARTICLE_AUDIT_NOTES.md):
  - [ ] P0 safety: emitter/spawn/ReadAlembic provider locking + immutable snapshots (same fix as solver cc05a8ac2); ScanlineRender motion blur must copy, not mutate the provider's data; solver cache-status labels must not evaluate from render threads
  - [ ] P1 determinism — batch A DONE 2026-07-25 (collided OR-across-substeps; dead-ID tombstones; solver fast-path after hash check + live-slot reset). REMAINING: per-frame emitter knob eval (fixes animated knobs + transform trail + dead Size Variance / Color From Image / Start Alpha knobs); monotonic IDs + Merge rekey; force physics (drag exp, gravity mass, attract softening, wind hash-by-id); forces-through-Merge (needs branch-scoping decision, see P2)
  - [ ] P2 subframe: forces take (time, dt); solver subframe lerp; sub-frame emission. (Cycles shutter samples: SUPERSEDED 2026-07-27 — velocity-based motion steps from the center frame, no re-sim, no ID matching needed)
  - [ ] P3 perf: DONE 2026-07-27 — collision knob hoist (per-frame CollisionEnv), all 7 force loops + ParticleAttribute multithreaded (ParticleParallel.h), Turbulence2D 2x dedup, preVel scratch reuse, curve LUTs, emitter colorVariance hoist. REMAINING: cache eviction (cacheMaxMB is currently a no-op); persistent viewport VBO; ScanlineRender shader/VBO reuse (per-sample vertex regen is the render-side bottleneck at 100k+)
  - [ ] P4 features: instance materials, ParticleExpression (reuse DeepExpression RPN engine), sprite textures, per-particle rotation, KnobGradient ramps in emitter, force falloff/mask framework, viewport force gizmos, Alembic interpolation
- [ ] **Linux follow-ups** (Linux port verified 2026-09-20: 9-distro CI matrix, Linux attached to numbered releases, RTX 4090 pod session):
  - [ ] **Attach the Linux AppImage to each numbered release** (same commit as the Windows package; run Linux Portable on that commit, download the AppImage + debug-symbols from the run or from the pre-release while it still points at that commit, `gh release upload <tag> ...`). (The rolling pre-release was dropped 2026-09-21: releases are numbered only, both platforms, same commit.) Noted in BUILDING.md (Linux section) and the local PACKAGING_NOTES.md.
  - [ ] **openfx-gmic (both platforms, optional)** — openfx-arena DONE on both platforms 2026-10-02; SeExpr nodes DONE 2026-10-07 (584 plugins); only G'MIC (GMIC.ofx) remains unbundled vs upstream. Upstream Natron bundles both (Text, ReadSVG, ReadPSD, G'MIC filters). Windows: MSYS2 has ImageMagick/poppler/librsvg packages, so arena is a normal 05-plugins addition; G'MIC is a very long compile. Linux: build the same deps into /usr/local in the portable image (cached under DEPS_KEY) and add both to `tools/linux/build-plugins.sh`. Do both platforms together so the packages stay identical.
  - [ ] **GPU Cycles (CUDA/OptiX)** — every build passes `-DWITH_CYCLES_DEVICE_CUDA/OPTIX=OFF`. Linux: CUDA toolkit + OptiX SDK in the portable build image, kernels compiled at build time, test on the GPU pod. Windows: harder, nvcc needs MSVC (the MSYS2/MinGW toolchain cannot drive it) — would need a separate MSVC kernel build step. Not required for parity between platforms; a feature decision.
- [ ] **Discord `#testing` forum for pre-release builds (2026-10-13)** — create the forum (Create Posts restricted to the maintainer, replies open; tags Needs testers / Windows / Linux / Confirmed / Still broken; guidelines: link the GitHub pre-release, say what changed and what to check, testers reply with OS + GPU + result). Then use it in the release flow: one post per test build (e.g. the OCIO `natron-2.6-test-issue4` pre-release for issue #4), flip the tag to Confirmed when enough replies say it works, close the issue, delete the pre-release, and edit the post to point at the numbered release. Companion to `#community-projects` (forum, created 2026-10-13: Nodes / Scripts / Templates / Integration / Help wanted).
- [ ] **Scatter node** (scatter points over geometry / a mask) and ParticleInstance driven by it. Point clouds themselves are done (PointsToParticles, see Done).
- [ ] **Deep sample picker** — pick the samples under the cursor in the viewer (DeepSampleFilter exists unregistered in Tier 3 and is a filter, not a picker).
- [ ] Material ramps / expressions / variations (Material3D side; particles have ParticleAttribute v2 ramps already)
- [ ] Shader updates for volumes (WIP — PrincipledVolume path works, remap curves in, needs more iteration)
- [ ] **Test all deep nodes** in the GUI — the 2026-07-24 audit was code-level (DEEP_AUDIT_NOTES.md, local); the Tier 1+2 "Needs Testing" lists below are still the checklist.
- [ ] **Deep validation gates** carried from the Blender-deep port: DeepFlatten-vs-Combined parity, VDB volumetric deep, Karma DCM comparison.
- [ ] **ParticleMaterial Phase 2** — temperature / blackbody mode (design in session notes); instance materials are in P4 above.

### Done (2026)

- [x] Denoise — CyclesRenderPass / CyclesRenderSettings Denoise knobs via OIDN (+ the CPU device-module fix). Ticked 2026-10-13.
- [x] Point clouds + ParticleInstance on point clouds — PointsToParticles adapter 2026-07-26 (any PointCloudProvider → ScanlineRender / Cycles / ParticleInstance), DeepToPoints camera unprojection, Blast round trip. Ticked 2026-10-13.
- [x] Use backplate in Cycles renders — shadow-catcher comp pass (`plate*(1-A) + RGB`) 2026-06. Ticked 2026-10-13.
- [x] Next release must ship the rebuilt `IO.ofx` — every package since 2026.09.15 is built from `tools/win-build/patches/openfx-io.patch` (the SeExpr release depends on it). Ticked 2026-10-13.
- [x] Generic per-knob lock (right-click → Lock Parameter) — 2026-07-27 (KnobHelper::setUserLocked, serialization v15).
- [x] Read: an empty Read given a file never guessed its colorspace — 2026-09-07 (`ReadNode.cpp`, decoder knobs held by the wrapper so the file change never reached the plugin).
- [x] Read/Write under an ACES config failed with `Color space 'default' could not be found` — 2026-09-09 (openfx-io patch, GenericOCIO fallback).
- [x] Project saved under one OCIO config failed under another (`'sRGB' could not be found`) — 2026-09-09 (synonym table + resolve on load).
- [x] PNG sequence in a fresh Natron still said `'default' could not be found` — 2026-09-13 (canonicalizeColorSpace fix in the patch).
- [x] Linux: intermittent abort on SIGTERM at shutdown — 2026-09-20 (self-pipe + QSocketNotifier; the CI matrix `shutdown` column watches it).
- [x] Material assignment for particles — ParticleMaterial 2026-07-27.
- [x] Fully test VDBs — EmberGen + Houdini fire/smoke via Cycles.
- [x] Blender deep — 2026-07-26, Blender PR #154410 ported into the Cycles fork + CyclesRender/CyclesRenderPass deep output (validation gates carried above).
- [x] Uniform Scale on ReadVDB — 2026-09-07.
- [x] ReadVDB frame-offset UX + single-frame VDB frame substitution + VDB error reporting — 2026-08-21 (a6ed2a97c, shipped in 08.24).

---

## ScanlineRender — Nuke parity

Matching Nuke's ScanlineRender controls.
Done + pushed: Antialiasing level (None/Low/Medium/High = MSAA), Overscan,
Projection Mode (Perspective / Orthographic / UV / Spherical), Ambient,
Transparency (`ffea831c4`), bg-input resolution/format conform (`ffea831c4` —
a connected bg/Reformat drives the output res AND format, Nuke-style).

Remaining:

- [ ] **Revisit Transparency semantics** — the `transparency` knob (on = respect surface alpha, off = force opaque) shipped 2026-06-17 in `ffea831c4` (rode along with the Project3D projective-texturing commit, disclosed in the message). It's committed + working; what's still open is whether the intended behaviour vs Nuke is right — our renderer already alpha-blends, so confirm the desired semantics before relying on it.
- [ ] **Tessellation max** — adaptive screen-space subdivision of polygons. Also the fix for the Spherical-projection pole/±180° seam distortion (coarse geo smears without it). Cycles got this on 2026-10-13 (per-mesh `Subdivision (Cycles)` group via `SubdivisionProvider.h`, Cycles' own OpenSubdiv dicer); ScanlineRender still needs a tessellation step of its own.
- [ ] **Z-blend (mode + range)** — blend intersecting / coplanar surfaces so they don't z-fight flicker (Nuke: none / smooth / linear + a range).
- [ ] **Depth of field** — Nuke does it on the MultiSample tab via `focus diameter` + `samples` (orbit the camera around the focal distance per sample; no f-stop knob). Needs the camera's focal distance.

## New nodes

- [x] **Project3D (camera-projection material shader)** — DONE, pushed 2026-06-17 (`b1d83b512`). Rebuilt **Project3D itself** as the material shader (plugs into a geo's mat input; projected by ScanlineRender; live preview in the 3D viewport for all geo types), matching Nuke's Project3D. **Project On** (front/back/both, default both), **Crop**, **Near/Far Clip** all work — and as of 2026-06-24 (`79d1fb988`) Crop + Project-On are honored in **both** the 3D viewport AND ScanlineRender (render discards culled/cropped fragments; viewport uses clamp-to-border + alpha-test + per-triangle facing cull). The separate "Project3DShader" node was dropped — Nuke's Project3D vs Project3DShader is just legacy-3D vs USD-3D (same function); we have one 3D system → one node. **REMAINING:** the **Occlusion** mode (none/self/world) knob + shader compare are wired, but the projector **depth pre-pass isn't built**, so occlusion currently projects through regardless of the setting ("self" first, then "world"). The matte-painting lock workflow uses a FrameHold on the projection camera.

- [x] **CameraTracker matchmove suite (ingested 2026-07-07)** — CameraTracker (full detect/track/solve at reference parity, planar quads, manual tracks + magnifier + nested table, focal from EXIF/self-calibration, scene orientation) + **PointCloudGenerator** (dense cloud from a solved camera) + **LensWarp** (undistort/redistort with the solve's lens model) + new **KnobTracksTable** knob type + libmv/ceres solver-core upgrades + the overlay-group null-deref core fix. **REMAINING (known-open list):** one hard forward-motion clip collapses at init (init-pair investigation queued); planar quads with corners leaving frame oscillate (designed fix: delta composition + hysteresis — fully-visible quads are production-usable); planar regions table (reuse the KnobTracksTable pattern); UHD >4k-track crash; plate-color the point clouds; distortion-at-render is via the LensWarp workflow (solved K1/K2 are not auto-applied to Camera3D/ScanlineRender).

- [x] **MergeMat (combine two materials — classic Nuke)** — DONE, pushed 2026-06-24 (`79d1fb988`). `Engine/Dev/Scene3D/MergeMat.{h,cpp}`: a `MaterialProvider` with A (foreground) + B (background) inputs, an Operation knob (none/replace/over/stencil/mask/plus/max/min) + Mix, that layers multiple Project3D projections onto one geo and **chains** (MergeMat→MergeMat) like classic Nuke. ScanlineRender flattens the tree into ≤4 layers composited per-fragment in the GLSL shader; the 3D viewport mirrors it multi-pass (one blended pass per layer) across all 5 geo types. A lone Project3D = 1 layer (single-projection unchanged). **LIMITS:** 4-layer cap; viewport blend ops over-exact / replace+plus approximated / rest→over (render does them properly); Cycles falls back to the foreground material (no layered projection yet — future MixShader combine).

---

## DevShuffle (Channel Routing)

### Known Issues

- **Output layer routing may not work correctly for custom layers.** When a user creates a custom output layer (e.g. "test") and routes channels into it, the data may still end up in Color.RGBA instead of the selected layer. Root cause analysis done — two fixes applied (removed duplicate layer declaration in getComponentsNeededAndProduced, added plane matching in render) but may need further testing with complex multi-layer EXR workflows.

- **Row 2 output layer is ignored.** `getComponentsNeededAndProduced()` only reads Row 1's outputLayer. If Row 2 targets a different output layer, it's never declared as a produced output. The render function also doesn't handle routing Row 1 and Row 2 to different output layers simultaneously.

- **Needs testing with:** multi-layer EXR files, multiple DevShuffle nodes in series, AOV passthrough.

### Files
- `Engine/Dev/Channel/DevShuffle.h/cpp`
- `Engine/Dev/Channel/KnobShuffle.h/cpp`
- `Gui/ShuffleWidget.h/cpp`
- `Gui/KnobGuiShuffle.h/cpp`

---

## Deep Compositing

### Known Issues

- Basic deep pipeline (DeepRead, DeepFlatten, DeepMerge, DeepToPoints, etc.) tested and working. DeepRead reads `####` sequences (2026-07-26); Dots/DevStamps on deep wires resolve centrally in `getDeepImageFromEffect`.
- 2026-07-24 full-suite audit (details local in DEEP_AUDIT_NOTES.md): crash-class trio FIXED+pushed; remaining tier-2 items — ~25 nodes keep stale deep output on input disconnect (blanket onInputChanged sweep), DCM (A/Z/ZBack-only) no-ops in Relight/ContactShadow/Normalize/Grade.

### Tier 1 Nodes — Needs Testing

- **DeepSplit** — test with various threshold values, soft edge blending
- **DeepPositionMatte** — works in pixel+depth space (not true world 3D). Default sizeZ increased to 50 for typical deep scenes. Test all 3 shapes + falloff.
- **DeepFog** — tested and working. Try different density/depth range combos.
- **DeepGodRays** — tested and working. Flat RGBA output — add/screen over flattened result.
- **DeepAO** — outputs AO as grey mask (R=G=B=A=ao) for grading over plate. May need intensity tuning.

### Tier 2 Nodes — Needs Testing

- **DeepRelight** — Estimates normals from depth gradients. Test: connect DeepRead → DeepRelight, adjust light position/direction, try all 3 mix modes (Add/Multiply/Replace). Check if normals look correct on different geometry. The normalScale knob controls how aggressively depth differences translate to surface angle — try values 0.1 to 10.

- **DeepContactShadow** — Darkens where samples are close in Z. **TODO: output shadow in alpha channel (like DeepAO) so it can be graded over plate.** Currently multiplies RGB only. Test: connect to a DeepMerge of two objects — should see darkening where they overlap in depth. Adjust proximity (Z distance threshold) and kernelRadius.

- **DeepConsolidate** — Test: connect after any deep pipeline, check that zero-alpha samples are removed, overlapping samples merged, output is sorted. Compare sample counts before/after in the info display.

- **DeepDepthWarp** — Test all 4 modes:
  - Remap Range: set inputNear/Far to actual Z range, outputNear/Far to desired range
  - Offset: add/subtract from all Z values
  - Scale: multiply all Z values
  - Power: non-linear depth remapping (power < 1 compresses near, power > 1 compresses far)
  - Connect DeepDepthWarp → DeepFlatten and compare with original to verify Z changes

### TODO

- ~~DeepWrite needs testing with actual deep EXR output~~ — exercised by the Cycles deep output (2026-07, user-confirmed deep EXRs)
- DeepDefocus bokeh quality could be improved
- DeepExpression needs documentation for available variables

---

## CameraTracker (3D Camera Tracking)

**Status: MVP pipeline complete.** Detect → Track → Solve → Camera3D output works end-to-end.

### Known Issues

- **~~Viewer overlay disabled~~** — FIXED. Root cause was two null pointer bugs in `Gui/ViewerTabPrivate.cpp` (Natron core bug). Overlay now works — green crosses at track positions, green trails showing recent motion.
- **Forward-motion shots produce bad solves** — Camera positions in the millions. The two-view essential matrix decomposition is degenerate for forward/dolly motion. Rotation-first fallback is implemented but not fully effective.
- **Tracking blocks GUI thread** — Natron freezes during tracking. Needs background thread (like TrackerNode's TrackScheduler).
- **"Export" tab** — Originally "Output" but renamed due to script name conflict with internal Output node.
- **~~Tracks and solve lost on save~~** — FIXED 2026-09-20 (see TODO 9). Big solves add a few MB of text to the .ntp; compress the blob if that ever matters.
- **~~F in the 3D viewer never framed an object while the solve cloud was shown~~** — FIXED 2026-09-20 in `Viewport3D` (selection before cloud; outlier-tolerant cloud fit).

### TODO

1. ~~Fix viewer overlay crash~~ DONE
2. ~~Mask region for feature detection~~ DONE — ROI knobs + yellow dashed overlay
3. ~~Manual tracker points~~ DONE — "Add Track Mode" checkbox + click to place
4. **Camera path smoothing** — post-solve filter to remove jumps on early frames
5. Improve solve quality further (homography decomposition fallback)
6. Move tracking to background thread with progress dialog
7. Track management (select/delete individual tracks, bidirectional tracking)
8. Test with lateral-motion footage (should produce much better solves)
9. ~~Persist tracks / solve / planars / orientation with the project~~ DONE 2026-09-20 — hidden `trackerState` knob, rewritten after every button and mutating viewer edit, restored in `onKnobsLoaded`; Status line reports what came back.

### Files
- `Engine/CameraTrackerNode.h/cpp`
- See also: CameraTracker STATUS.md for detailed status

---

## 3D System / Scene3D

### Known Issues

- None currently — Camera3D, Card3D, Sphere3D, Scene, ScanlineRender all working in 3D viewport.

### Completed (2026-06-18) — FastVolumeRender ingest + Volume3D overhaul + viewport previews + ReadAlembicArchive fixes

- **FastVolumeRender** — real-time GPU VDB volume node (wgpu-native compute ray-marcher) ingested as a built-in sibling to CyclesRender; scene-driven lighting from Light3D (Distant=sun, Dome=ambient, multi-light Point/Spot/Area-beam each self-shadowed, fire-as-light), per-frame compression + uniform-buffer cache, multi-plane AOVs incl. per-light-group. Gated `NATRON_FASTVOLUME` (external wgpu dep — see BUILDING.md). Verified NVIDIA-only. **Follow-ups:** test AMD/Intel GPUs; brick compression is single-threaded (cold-frame cost); beauty-only / async readback to cut the ~45 ms draw floor.
- **Volume3D** — procedural-cloud overhaul (Sphere/Box + Enable-Noise: warp / coverage / erosion / edge-detail / seed / wind; vertical profile: base/top flatness + height-falloff; presets). Feeds FastVolumeRender (GPU, density-only). Possible polish: soft box edges, density-remap curve.
- **3D-viewport previews** — soft fire/smoke splats for Volume3D + ReadVDB (trilinear sampling, cached per path/frame/res, `viewportDisplayRes` slider).
- **ReadAlembicArchive viewport** — fixed the giant locator gizmo on baked-unit-scale archives (`drawTransformNode` was re-applying `localMatrix` on top of the dispatch's already-applied `worldMatrix` + inheriting the baked scale → now drawn once at a constant per-axis world size); added **Show Locators** + **Locator Size** knobs (Display page); **F (frame selected)** now fits the selection's real world-space mesh AABB so it tracks the user scale.

### Completed (2026-06-06) — Material override + archive transform + viewport isolate + fixes

- **GeoMaterialOverride ("Material Override") node** — per-sub-object materials on a
  ReadAlembicArchive without duplicating geo. `archive → Material Override → Scene`;
  Geo (input 0) passthrough + Mat (input 1). `surfaces` knob lists archive paths
  (exact / ancestor / bare-leaf match). Decorator: `SceneGraph::rebuild` tags
  `SceneNode.materialNode`; `collectSceneNodes` descends the Geo input; renderer
  precedence = downstream override > per-part > archive base. Disabled node bypasses.
- **Surface picker** — `Gui/MaterialOverridePickerWidget` (checkable tree from the
  connected archive, writes the `surfaces` knob), injected via
  `NodeSettingsPanel::initializeExtraGui`. No Q_OBJECT (lambda connects).
- **Render-cache fix** — CyclesRender scene hash now includes the per-part override
  (flag + override material params) so Surfaces/material edits re-render.
- **CyclesRender "Refresh Passes" button** — clears cache + refreshes metadata +
  re-renders viewers, for when a toggled AOV doesn't propagate without scrubbing.
- **AlembicTreeWidget crash fix** — unticking a surface freed the clicked item mid
  `itemChanged` (self-induced reload → `_tree->clear()`); guarded with
  `_applyingExcluded`. Files: `Gui/MaterialOverridePickerWidget.{h,cpp}`,
  `Engine/Dev/Scene3D/GeoMaterialOverride.{h,cpp}`, `GEO_MATERIAL_OVERRIDE_DESIGN.md`.
- **ReadAlembicArchive Transform tab** — Translate/Rotate/Scale + Uniform Scale on
  the archive root SceneNode → scales/moves the whole archive (worldMatrix
  propagation). `ReadAlembicArchive.cpp` + `SceneGraph.cpp`.
- **3D viewport "Isolate Selected"** — new second toolbar row + toggle; draws only
  the selected node + descendants. `Gui/Viewport3DTab.cpp`, `Gui/Viewport3D.{h,cpp}`.
- **Read node grow-on-scrub fix** — `NodeGui::adjustSizeToContent` fits width to
  content deterministically (no `boundingRect()` pen-margin creep). `Gui/NodeGui.cpp`.

### Completed (2026-06-04) — Geo auto-load on project open + viewport / review QoL

- **Geometry & Alembic nodes load on project open** — `ReadGeo`,
  `ReadAlembicArchive`, `ReadAlembicCamera`, `ReadAlembicTransform` only read
  their file inside `knobChanged` (file change / **Reload** click); restoring a
  saved knob value on project load doesn't fire `knobChanged`, so every loaded
  scene needed a manual Reload per geo node. Each node now overrides
  `onKnobsLoaded()` (post-deserialization hook) and re-runs its existing load
  path on the restored file. `ReadGeo`'s `.obj`/`.abc` dispatch + `isLoading`
  guard + metadata refresh was factored into a shared `loadGeoFromFile()`;
  `ReadAlembicArchive` also refreshes metadata. Empty path = no-op.
- **Backdrop renders as a flat color** — `NodeGraphRectItem` painted a
  top-to-bottom gradient over every node; added an opt-in flat mode
  (`setFlat`) enabled for backdrops only in `NodeGui::createGui`, so a Backdrop
  shows the picked color exactly (Nuke-style) while other nodes keep the
  gradient. (`Gui/NodeGraphRectItem.{h,cpp}`, `Gui/NodeGui.cpp`)
- **Read "Open in RV" button** — mirrors the Write node: "RV Executable" knob
  (pre-filled from `NATRON_RV_PATH`) + "Open in RV" button launching RV/OpenRV
  detached on the source pattern for fast input review. (`Engine/ReadNode.cpp`)

### Completed (2026-05-30) — CyclesRenderSettings node + wiring

- **`Engine/Dev/Cycles/CyclesRenderSettings.{h,cpp}` (new)** — sink node
  with ~13 getters covering samples + denoise + integrator bounces + DOF
  (enabled/focus/blades/rotation in degrees) + motion blur
  (enabled/shutter/position). Knob layout: Render (samples, denoise) /
  Integrator (4 bounce counts) / Depth of Field (4 knobs) / Motion Blur
  (3 knobs). Defaults match CyclesRender's existing knob defaults
  verbatim so swapping the source of truth produces identical output.
  Originally scoped with a `CyclesSettingsProvider` abstract interface
  (mirroring `CameraProvider` / `MaterialProvider`), but Qt6's AUTOMOC
  silently skipped Q_OBJECT under multi-inheritance with a non-QObject
  second base — fell back to duck typing on the concrete class.
- **Registration** — `PLUGINID_NATRON_CYCLESRENDERSETTINGS` added to
  `Engine/EffectInstance.h`; `registerBuiltInPlugin<CyclesRenderSettings>`
  added next to the other Cycles plugins in `AppManager.cpp`.
- **CyclesRender wiring.** Input count 3 → 4; slot 3 = "settings",
  optional. New `onInputChanged` hides the Render / Integrator / DOF /
  Motion Blur knobs via `setSecret(true)` when a CyclesRenderSettings is
  wired (Output / AOV / Focus helper / EXR knobs stay visible since they
  remain CyclesRender-only). `render()` resolves the provider once at the
  top of the function and threads each consumer through a ternary:
  `settings ? settings->getX() : _imp->X.lock()->getValue()`. The
  integrator resolution moved above the cache hash (was inside the
  cache-miss branch); changing bounce counts now invalidates the hash and
  triggers a re-render (was a latent bug).
- **CyclesRenderPassManager wiring.** Input count 3 → 4; slot 3 =
  "settings", optional. Provider resolved once in
  `parseAndDumpActivePasses` and threaded into `renderFrameForBatches`
  via a new parameter. Per batch, DOF / Motion Blur / Integrator structs
  are populated from the provider when connected and set on
  `CyclesPassRequest`. DOF apertureSize derives from the active camera's
  focal length + F-Stop (cameraOverride first, then input 2). When the
  Settings input isn't connected, the renderer falls back to its own
  defaults (today's behavior). Per-pass JSON `samples` still wins over
  the provider for that pass. New stderr line "Settings input: connected
  / not connected" announces which path is taken.

### Completed (2026-05-30) — CyclesRenderPassManager — light-group / object / camera scoping + non-EXR output

- **`@all_light_groups` magic AOV token.** Drops the
  separate-file `lg_key_example` from the seed JSON in favor of the
  production relight pattern: beauty bundles every light group as a
  layer. `parseAndDumpActivePasses` enumerates scene lights up front
  (one `enumerateSceneLights` call, two consumers: the diagnostic dump
  and the AOV expander). The per-pass AOV parser dedupes via a
  `seen` set so explicit `Combined_<group>` + the token can co-exist.
- **Per-pass object scoping** — `candidateObjects` / `excludeObjects` /
  `soloObject` mirror the light-scoping JSON fields.
  `CyclesPassRender.{h,cpp}` gains `SceneGeoInfo` + `enumerateSceneGeo`
  (same input-1 → optional CyclesRenderPass → Scene3D/Group3D walk as
  `enumerateSceneLights`, just collects everything that isn't a
  Light3D). `resolveActiveObjects` honors solo > candidates >
  "all-minus-excludes". When scoped, a full `ObjectVisibility` map
  covering every scene node is built (visible = `rayVisibility=0x7FF`,
  scoped-out = `isExcluded=true`) and routed through
  `CyclesPassRequest::visMap`. Unscoped batches pass `nullptr` so the
  renderer skips the visibility code path entirely.
  `parseLightList` renamed to `parseNameList` (now used by both
  scopings).
- **Per-pass camera override** — `cameraOverride` takes a fully-
  qualified script name of any `CameraProvider`-derived node anywhere
  in the project. `CyclesPassRequest` grows a `const CameraProvider*
  cameraOverride` (header pulls in `CameraProvider.h`); the helper
  consults it first, falls back to input slot 2, then to the
  renderer's hard-coded defaults. Resolution in the manager goes
  `getApp()->getNodeByFullySpecifiedName` → `dynamic_cast`; a
  non-empty-but-unresolvable name aborts the batch with a clear
  stderr line instead of silently rendering the wrong angle.
  `enumerateProjectCameras` (uses `getProject()->getNodes_recursive`)
  dumps every candidate node so users can match what to type.
- **PNG / TIFF / JPEG output.** `CyclesRenderer::saveSingleImage`
  joins `saveMultiLayerEXR`, dispatching on file extension:
  PNG = 8/16-bit + deflate; TIFF = 8/16/32-bit + ZIP/LZW/None; JPEG =
  8-bit RGB only, `compression` reinterpreted as quality 1-100. Beauty
  `Combined` writes RGBA in PNG/TIFF; other AOVs write RGB so
  scalar-broadcast AOVs (Depth/AO) don't end up with alpha=0. The
  manager's per-pass save loop dispatches by extension on
  `resolvedPaths[idx]`: `.exr` → existing multi-layer; other formats
  loop the spec's AOVs and inject `_<AOVName>` before the extension on
  multi-AOV passes so AOV files don't overwrite each other. Single-AOV
  passes write to the path as-is.
- **Batching key** now spans samples + active-lights set +
  visible-objects set + camera-override name. Specs with identical
  scoping still batch together; any difference forces a new Cycles
  session. Per-batch stderr line includes
  `lights=[...] objects=[...] cam=<name|<input2>>` so each batch's
  scope is visible at a glance.

### Completed (2026-05-29) — CyclesRenderPassManager — real Cycles output + batching + frame range + per-pass output

- **`Engine/Dev/Cycles/CyclesPassRender.{h,cpp}` (new)** — exposes
  `renderCyclesPassesForEffect(effect, CyclesPassRequest, outBuffers,
  errOut)`. Builds the scene graph from the effect's input 1 (walking
  through optional `CyclesRenderPass`, then `Scene3D`/`Group3D` containers),
  bakes Material3D textures, pulls camera params from input 2, and
  calls `CyclesRenderer::renderToBufferWithCameraMultiPass`. Logic
  intentionally duplicates the corresponding block of
  `CyclesRender::render()` for this phase (5A.1); 5A.2 will refactor
  CyclesRender to call the helper too and delete the duplicate.
- **Batching engine (step 6).** Active passes grouped by hash of
  `samples` (the only per-pass override wired today; future per-pass
  camera / visibility / lights / shader keys extend the bucket). Per
  batch: render the union of all batch members' AOVs in ONE Cycles
  session, then demux per-pass via a filtered buffer map and call
  `saveMultiLayerEXR` once per pass. Common case (passes share
  scene state): N passes from 1 Cycles session instead of N sessions.
- **Frame range support.** New knobs: `frameMode`
  (Current / Range / Range No Re-render), `frameStart` (default 1),
  `frameEnd` (default 100), `frameIncrement` (default 1). Render to
  Disk wraps the batching engine in a frame loop; each frame
  re-resolves `####` etc. and runs the batches independently. No
  Re-render mode skips frames whose ALL output files already exist on
  disk — useful for resume after interrupt or for incremental updates.
- **Project format auto-detect.** Resolves output width/height via
  `effect->getApp()->getProject()->getProjectDefaultFormat()` and uses
  that for every Cycles request. Falls back to 1920×1080 only if no
  project is available. Logged in stderr alongside the frame mode
  banner (`Frame mode: ..., output=WxH`).
- **Per-pass output settings.** JSON fields `bitDepth` (`16-bit Half` /
  `32-bit Full`) and `compression` (ZIP / ZIPS / PIZ / DWAA / DWAB /
  RLE / PXR24 / B44 / B44A / None) are now parsed and threaded through
  to a new `CyclesRenderer::saveMultiLayerEXR` 5-arg overload taking
  `ExrOutputOptions { bitDepth, compression }`. Case-insensitive
  matching with safe fallback to float32 + ZIP on anything unknown.
  Existing 3-arg overload retained for backward compat with
  CyclesRender's manual EXR button. `format` field is parsed too but
  PNG/TIFF/JPEG remain on the future-work list — MVP supports
  multi-layer EXR only.

### Completed (2026-05-29) — CyclesRenderPassManager MVP 1-5C (new sink node)

- **`Engine/Dev/Cycles/CyclesRenderPassManager.{h,cpp}`** — new sink node
  registered as `fr.inria.built-in.CyclesRenderPassManager` in the 3D
  category. Mirrors CyclesRender's input layout (bg / obj / cam) so it
  drops into existing scene wiring.
- **JSON-backed pass list.** Single `passesJson` `KnobString`
  (multi-line) seeded with a 2-pass default (beauty Combined + data
  Depth/Normal/UV). Persists in project files via normal knob
  serialization — verified round-trip on save/load.
- **Reset to Default button** — restores the seed JSON without
  re-creating the node.
- **Render to Disk button (5C scope)** — parses the JSON via Qt's
  `QJsonDocument`, filters by the data.js active rule
  (`enabled && output && !mute && (!soloActive || solo)`), resolves
  dollar-token paths (`$PASS` from the spec, `$SHOT` / `$RENDER` from
  env vars with `"shot"` / `"/tmp"` fallbacks), then frame-pattern
  resolves (`####` / `%04d` / trailing digit group, same logic as
  `CyclesRenderer::resolveTextureFrame`), and writes synthetic 64×64
  multi-layer EXRs at the resolved paths. Layer/channel names match
  the existing `CyclesRenderer::saveMultiLayerEXR` convention so files
  open in Read with the expected layer dropdown.
- **Architecture + open questions** documented in
  `RENDER_PASS_MANAGER_DESIGN.md` (local-only). Tracks the batching
  rule (group passes by shared scene state — camera+vis+light+samples+
  overrides — and run one Cycles session per batch with the union of
  AOVs), open questions (preview output, custom widget priority,
  token vocabulary, material override scope), and the MVP slice that
  validates each.
- **Audits + catalog** in `CYCLES_PASS_AUDIT.md` and `CYCLES_PASS_CATALOG.md`
  (local-only). The audit documents the current pass plumbing in
  `CyclesRender.cpp` (12 enabled passes via 12 knobs, single-Cycles-call
  multi-pass via `NatronMultiPassOutputDriver`, what controls already
  exist via the upstream `CyclesRenderPass` node, what's missing for the
  spec). The catalog enumerates all 49 `PassType` enums from
  `D:\_vfx_claude_2025\cycles\src\kernel\types.h:497-581` bucketed
  across the 6 categories the UI uses (Beauty / Shadows / Additive /
  Data / Reflection-Refraction / Matte-ID), plus the non-enum mechanisms
  (cryptomatte bitmask, light groups, AOVs, shadow catcher, holdout,
  denoising auto-allocation).

### Pending — CyclesRenderPassManager nice-to-haves

- **Shadow Catcher AOV (raw accumulator + sample count)** — we
  expose `ShadowCatcherMatte` (`PASS_SHADOW_CATCHER_MATTE`), which in
  approximate mode contains "non-catcher objects + catcher with
  shadow baked in" — the practical beauty pass when shadow catchers
  are in the scene. The other two passes in Cycles' canonical trio
  (`PASS_SHADOW_CATCHER` raw accumulator + divide-by-Combined in
  accessor + `PASS_SHADOW_CATCHER_SAMPLE_COUNT`) would let users
  composite shadow against an external plate explicitly. Exposing
  those requires registering all three passes and documenting the
  comp formula `final = (Combined / SHADOW_CATCHER) * plate +
  SHADOW_CATCHER_MATTE over plate`. First attempt returned uniform
  1.0 because the accessor's internal divide bottoms out at the
  default when only `PASS_SHADOW_CATCHER` is populated.
- **Custom UI widget for the pass table** — DONE (2026-06-01,
  uncommitted). New `KnobPassTable` (type `"CyclesPassTable"`) +
  `Gui/PassTableWidget` + `Gui/KnobGuiPassTable`, mirroring the
  DevShuffle custom-knob pattern (GUI matched by knob typeName). Backing
  store stays the same pass-list JSON string, so the renderer / save /
  load / undo are unchanged. Increments: (1) spreadsheet table
  (Name/Type/On/Samples/AOVs/File + Add/Remove), (2) readability
  styling, (3) per-pass "Selected Pass" detail panel for the non-column
  fields, (4) discovered-name dropdown pickers for the object/light
  scoping fields + a "Refresh Objects" button, backed by a new
  `CyclesRenderPassManager::discoverSceneObjects()`, (5) AOV checkbox
  grid (ticks ↔ the pass `aovs` array; custom/token AOVs preserved),
  (6) live multi-plane **preview**: "Preview Selected" renders the chosen
  pass to a connected Viewer with each ticked AOV as a Viewer layer —
  `render()` rewritten from a transparent-black sink, secret
  `previewPassIndex` knob, node made `isMultiPlanar()` +
  `getComponentsNeededAndProduced`. Deferred polish: checkable
  multi-select dropdowns, camera/material pickers, collapse the tall
  detail panel into sub-groups, "clear preview" affordance. See
  `PASS_TABLE_WIDGET_NOTES.md` (repo-root-adjacent, not committed).

### Completed (2026-05-30) — Per-pass material override + visibility promotions

- **JSON model.** Four new fields per pass: `materialOverride` (script
  name of a Material3D-like node), `shadowCatcherObjects`,
  `holdoutObjects`, `traceObjects` (semicolon-separated script names).
- **`CyclesRenderer::renderToBufferWithCameraMultiPass` + `syncSceneWithCamera`**
  gain a `MaterialProvider* materialOverride` param. The per-mesh
  `createMaterialShader` call site substitutes the override when set
  so every mesh in the batch uses the same shader. Particles + volumes
  keep their own shader paths (no override).
- **`CyclesPassRequest::materialOverride`** threads through
  `executeCyclesPasses` to the renderer.
- **`enumerateProjectMaterials`** mirrors `enumerateProjectCameras` and
  prints every `MaterialProvider`-derived non-geo-wrapper node in the
  project for the diagnostic dump. `hasMaterialInput()` filters out
  geo nodes (Sphere3D, Card3D, …) so only genuine material sources
  appear.
- **`renderFrameForBatches` visMap construction** extended: builds a
  full map covering every scene object when ANY of object scoping,
  shadowCatcherObjects, holdoutObjects, traceObjects is set. Per
  object: excluded → `isExcluded=true` (rayVis 0); shadow catcher
  → rayVis 0x7FF + `isShadowCatcher=true`; holdout → rayVis 0x7FF +
  `isHoldout=true`; trace → rayVis 0x7FE (ALL & ~CAMERA); else default
  visible. Priority: excluded > SC > HO > TR.
- **`batchKeyFor`** extends with `|mat=…|sc=…|ho=…|tr=…` segments so
  different overrides / promotions force separate Cycles sessions.
  Same override + same promotions still batch together.
- **Per-batch stderr line** prints `mat=`, `sc=[…]`, `ho=[…]`, `tr=[…]`
  alongside the existing scoping summaries. Material/SC/HO/TR
  resolution that fails the lookup aborts that batch loudly.

### Completed (2026-05-30) — CyclesPassRender prepare/execute split (5A.2)

- **`Engine/Dev/Cycles/CyclesPassRender.{h,cpp}`** — refactored from a
  single `renderCyclesPassesForEffect()` into a two-step API:
  - `prepareCyclesPasses(effect, req, out, err)` walks input 1 (through
    optional CyclesRenderPass into Scene3D/Group3D), builds the scene graph,
    bakes Material3D input textures, and resolves the camera
    (override > input 2 > defaults). Fills a new `CyclesPassPrepared`
    struct with the resolved `sceneGraph`, `camTX..camVA`, and the
    discovered `CyclesRenderPass*`.
  - `executeCyclesPasses(renderer, prepared, req, outBuffers, err)`
    invokes `renderToBufferWithCameraMultiPass` on a caller-owned
    `CyclesRenderer&`. CyclesRender uses `_imp->activeRenderer` for
    cross-frame `cancelRender()`; PassManager hands in a fresh local
    instance per batch via the wrapper.
  - `renderCyclesPassesForEffect()` retained as a thin wrapper for the
    PassManager (prepare + local renderer + execute).
- **`Engine/Dev/Cycles/CyclesRender.cpp`** — `render()` swaps out two
  large duplicated blocks for `prepareCyclesPasses` + `executeCyclesPasses`
  calls. The cache hash block reads `sceneGraph` / `renderPass` via
  local aliases bound to `prepared`, so hash inputs are bit-for-bit
  identical pre/post-refactor and existing cache behavior is preserved.
  CyclesRenderPass visibility resolution stays in the cache-miss branch but
  writes into `req.visMap` / `req.activeLights` rather than separate
  pointer locals. CyclesRender::render() drops ~70 lines net.

### Completed (2026-05-29) — CyclesRender Mist AOV + single-value display fix

- **`Engine/Dev/Cycles/CyclesRender.cpp` + `CyclesRenderer.cpp`** — added
  PASS_MIST end-to-end via the now-canonical 5-step add-pass recipe: knob
  → `getEnabledPasses` → `passNameToPlane` → `standardPasses[]` table →
  per-pixel broadcast block. Proves the pattern is reusable for the ~33
  remaining unwired Cycles passes (motion vector, position, denoising aux,
  volume direct/indirect, etc.; cryptomatte was wired 2026-11-04, see
  `CRYPTOMATTE_PLAN.md`).
- **Display fix for single-value AOVs.** Depth / AO / Mist were defined as
  1-channel "A" planes, which Natron's viewer in default RGB mode renders
  as black (R/G/B undefined). Switched all three to 3-channel R/G/B
  planes with the scalar broadcast in the per-pixel blit. Bonus: AO now
  displays correctly too.
- **Recipe + trap saved as memory entries** — `reference_cycles_add_pass_recipe.md`
  (5-step pattern) and `feedback_natron_single_channel_plane_display.md`
  (the 1-ch "A" display trap).

### Completed (2026-05-29) — SphericalTransform Faces format

- **`Engine/Dev/Transform/SphericalTransform.{cpp,h}`** — input count 1 → 7;
  slot 0 is the legacy single-image source (`img`), slots 1-6 are per-face
  cubemap inputs labeled `-Z, +Z, -X, +X, -Y, +Y` (canonical / Nuke order).
  When `Input Projection = Cubemap` AND `Input Format = Faces`, render()
  pre-fetches each connected face into a `FaceSource` array and per output
  pixel computes its 3D direction → `cubeFaceFromDirection()` → looks up
  the internal-face → slot mapping via `kInternalFaceToFaceSlot[]` →
  reseats sampling state at that face. Missing faces output black per spec.
- **`getRegionOfDefinition` + `getPreferredMetadata` fallback** — slot 0
  may legitimately be empty in Faces mode; both fall through to the first
  connected face input as the size reference instead of returning failure
  (an early failure poisons the engine cache for subsequent knob changes).
- **`isInputOptional` returns `true` for all slots.** The root-cause bug
  fix — when slot 0 is mandatory and disconnected, the viewer's
  `checkTreeCanRender_internal` (`Engine/ViewerInstance.cpp:702-730`)
  silently bails out before any RoD/render call. Matches the pattern in
  Scene3D / DevShuffle / ScanlineRender / ParticleInstance / ParticleMerge
  / Group3D / CyclesRender.
- **Trademark scrub** — replaced 9 references to a competing compositing
  host with neutral phrasing (`"canonical order"`, `"compositing DCCs"`,
  `"standard optical models"`, etc.) across `SphericalTransform.{cpp,h}`
  and `SphericalProjections.h`.

### Completed (2026-05-28) — Scene-wide motion blur + GLSL closeout + 3D viewport `F` in look-through

- **Scene-wide multi-sample motion blur** — `Engine/Dev/Scene3D/ScanlineRender.cpp`. New "Motion Blur" group on the Output tab: `Samples`, `Shutter`, `Shutter Offset` (Centered / Start / End / Custom — mirrors Nuke's ScanlineRender), `Custom Offset`, `Temporal Jitter` (deterministic per-(sample, frame) hash). Per-sample loop re-evaluates the camera (view + proj + projView), re-extracts every animated geo at sub-frame time, and re-queries instances with manual `pos + vel * sampleDt` extrapolation (the particle sim only runs once per frame, so getInstances/getParticles at sampleTime return frame-time data — extrapolation is required). Particle velocity-stretch cheat mode preserved for `motionSamples == 1`.
- **Animated Alembic sub-frame interpolation** — `Engine/Dev/Scene3D/ReadAlembicArchive.cpp` + `Engine/Dev/Scene3D/ReadGeo.cpp`. `getMeshDataAt` / `getEntryWorldMatrix` / `updateTransformAtTime` / `updateVerticesAtTime` all lerp between bracketing samples instead of snapping `floor(time + 0.5)`. Both timeMode 0 (per-frame) and timeMode 1 (source-time) paths use continuous sample indices. `ReadAlembicCamera` already correct (samples stored as Natron knob keyframes which interpolate natively).
- **Cycles vertex motion blur for Alembic** — `Engine/Dev/Cycles/CyclesRenderer.cpp`. Added `int archiveEntryIdx = -1` to `SceneNode` (`Engine/Dev/Scene3D/SceneGraph.{h,cpp}`) so the renderer can re-query the upstream archive at sub-times. Hoisted shutter open/close outside the per-node loop. Mesh path now sets `mesh->set_use_motion_blur(true)` + `set_motion_steps(3)` and populates `ATTR_STD_MOTION_VERTEX_POSITION` with sub-time vertex positions for both ReadAlembicArchive and ReadGeo sources. Vertex motion blur only — xform motion deferred (requires SceneGraph parent-chain re-eval at sub-time).
- **GLSL volume rendering migration** — `Engine/Dev/Scene3D/ScanlineRender.cpp`. ReadVDB + procedural Volume3D ray-march migrated from legacy fixed-function (`gl_ModelViewMatrix` / `gl_Vertex` / `gl_FragColor`) to GLSL 3.30 core with explicit `u_modelView` / `u_projView` uniforms. New `drawVolumeProxyCube` helper builds a transient 36-vertex VBO + glDrawArrays, replacing the `glBegin(GL_QUADS)` immediate-mode draw. `GL_LUMINANCE` → `GL_R32F` / `GL_RED` for core-profile compatibility (shader still reads `.r`, no behavior change).
- **GLSL ParticleInstance migration** — `Engine/Dev/Scene3D/ScanlineRender.cpp`. New `kInstanceVert` / `kInstanceFrag` shader pair (modeled on `kBeautyVert/Frag` but trimmed: per-instance color uniform, no texture/STW, stretch-fade uniforms for cheat-mode MB). One VBO per geo type built once per render with interleaved pos3 + normal3 + uv2 (stride 8); Cube3D forwards `CubeVertex.u/v`, Sphere3D gets synthesized spherical UVs. Per-vertex flat normals derived from triangle cross-product. Per-instance loop builds `localMatrix` (T·R·S) + `normalMatrix` (transpose(inverse(3x3))), uploads uniforms, `glDrawArrays`. Instances now participate in MRT — Normal / UV / Pref / Velocity AOVs all written (legacy immediate-mode path skipped MRT entirely). Multi-sample MB uses per-instance velocity extrapolation as above.
- **Normal AOV fix for file-loaded meshes** — `Engine/Dev/Scene3D/ScanlineRender.cpp`. ReadGeo and ReadAlembicArchive paths weren't populating `geo.normals` → GLSL `normalize(vec3(0))` returns NaN → renders white in float AOV. Added `computeVertexNormalsFromTris` helper (area-weighted face-normal averaging per vertex), called from both mesh paths. Procedural shapes (Sphere3D etc.) already had explicit normals — unchanged.
- **Non-cubic VDB 3D texture** — `Engine/Dev/Scene3D/ReadVDB.{h,cpp}` + `Engine/Dev/Scene3D/ScanlineRender.cpp`. `VDBVolumeData::resolution` → `resX/resY/resZ`. Sampling loop maps the largest VDB axis to `maxResolution`, scales other axes proportionally (min 8 per axis), preserving the VDB's voxel aspect. Non-cubic smoke / fire no longer renders as a soft blob filling the bounding box.
- **Legacy fixed-function stack removed** — `Engine/Dev/Scene3D/ScanlineRender.cpp`. With volume + instance now GLSL, the per-sample `glMatrixMode` / `glLoadMatrixf` calls inside the multi-sample loop have no remaining consumers and are gone. Every draw path in ScanlineRender is now GLSL 3.30 core, uniform-driven.
- **3D viewport `F` works in look-through** — `Gui/Viewport3D.cpp`. F (Frame Selected / point cloud / reset) now also handles look-through-camera mode: if the look-through source is an editable Camera3D, the camera node's translate knobs get rewritten so the framed target sits at framing distance along the camera's view direction, preserving its rotation. ReadAlembicCamera (read-only) falls back to perspective-mode framing so the user still gets a useful view.

### Completed (2026-05-27) — ParticleAttribute (V2 three-section design) + KnobGradient + ScanlineRender Solid

- **ParticleAttribute** — `Engine/Dev/Particles/ParticleAttribute.{h,cpp}`. ParticleModifier passthrough with **three always-visible sections** (Color / Pscale / Alpha). Each section: Enable, Isolate (radio across sections), Source (Age/Lifetime / Speed / Velocity / Position / BounceCount / SpawnIndex), Source Min/Max + Fit button, editor (Gradient for Color, KnobParametric Curve for Pscale + Alpha), Mix, Reset, and a live read-only Summary label. Top-level **Reset All** button restores every section. `applyForce` iterates particles once, applying all enabled sections (Color → RGBA via gradient sample; Pscale → size via curve; Alpha → a via curve). Defaults: warm fire gradient for Color, ease-out (ending at 0.1 so dying particles stay visible) for Pscale, bell for Alpha. Placement: downstream of `ParticleSolver` (the solver's step-6 appearance-resync overwrites the modifications otherwise).
- **KnobGradient + KnobGuiGradient + GradientWidget** — new custom knob infrastructure backing ParticleAttribute's Color section. Engine: `Engine/Dev/Particles/KnobGradient.{h,cpp}` stores stops as a comma-separated YAML-safe string (`"0,ffd14aff,0.45,ff5a00ff,1,1a0010ff"` — `:` and `|` separators both broke project load, comma matched the KnobShuffle precedent). Gui: `Gui/KnobGuiGradient.{h,cpp}` + `Gui/GradientWidget.{h,cpp}` is a draggable gradient bar with click-to-add stops, drag-to-move, double-click-to-edit (QColorDialog), right-click delete. Registered in both `KnobFactory.cpp` (Engine) and `KnobGuiFactory.cpp` (Gui) mirroring how KnobShuffle is wired.
- **ScanlineRender Solid mode** — `Engine/Dev/Scene3D/ScanlineRender.cpp`. New `Solid` knob on the Particles page. When on: blend func switches to `GL_ONE / GL_ZERO` (replace), depth-write enabled so particles occlude each other and the scene, and disc/sphere/sprite fan rings use full alpha at edges instead of fading to 0. Closes the "I want opaque hard-edged particles" gap (default behavior was soft fade-to-transparent for compositor-style blending).
- **Phase 7 polish** — Reset All button at top of ParticleAttribute, live Summary labels per section, refined tooltips on Source/Source Min/Source Max/Mix with concrete examples and unit hints.

### Completed (2026-05-27) — Alembic particle round-trip + ParticleSolver multi-frame cache

- **WriteAlembicParticles** — new node, `Engine/Dev/Particles/WriteAlembicParticles.{h,cpp}`. Passthrough particle node (extends `ParticleModifier` with a no-op `applyForce`, particles flow through unchanged). Knobs: `File` (KnobOutputFile, .abc path) and `Bake` button. Clicking Bake iterates the project's `getFrameRange()` at `getProjectFrameRate()` FPS, pulls particles from input 0 each frame via `ParticleProvider::getParticleData()`, and writes an OPoints sample per frame containing positions, IDs, velocities (as the standard velocities slot), plus RGBA color (`Cd` C4f) and per-particle size (float) as arbGeomParams. Uses `Alembic::AbcCoreOgawa::WriteArchive` + `Alembic::AbcGeom::OPoints`. Synchronous on the UI thread (no progress dialog yet — per-frame status logged to stdout). Registered as `fr.inria.built-in.WriteAlembicParticles`. **First disk-writing node in the 3D system.** Verified end-to-end: baked file loads cleanly in Houdini's particle view.
- **ReadAlembicParticles** — companion read node, `Engine/Dev/Particles/ReadAlembicParticles.{h,cpp}`. Inherits `EffectInstance + ParticleProvider` (a source, no inputs). Knobs: `File` (KnobFile), `Reload`, `Info` (read-only label showing "N samples, M-K particles"). On file change, opens the archive via `Alembic::AbcCoreFactory::IFactory`, walks to find the first `IPoints` (depth-first), and pre-loads every sample into RAM (positions, IDs, velocities, optional `Cd` color + `size` from arbGeomParams). `getParticleData(time)` maps Natron-time → Alembic seconds via project FPS, snaps to nearest sample via `TimeSampling::getNearIndex`, builds a `ParticleData` from the pre-loaded arrays. Marks itself frame-varying via `getPreferredMetadata` when sample count > 1 (mirrors the `ReadAlembicArchive` precedent — without it Scene3D/ScanlineRender would freeze on a single frame). V1 picks the first IPoints; multi-points dropdown is future work. Closes the round-trip: Solver → WriteAlembicParticles → (edit in Houdini) → ReadAlembicParticles → downstream.
- **ParticleSolver multi-frame RAM cache** (Phase A skeleton + Phase B wiring landed together):

- **Phase A — skeleton** (landed first): added "Cache" page on ParticleSolver with knobs `Cache Simulation` (bool, default on), `Max Cache (MB)` (default 1024, range 64-16384), read-only labels `Cached Frames` and `Cache RAM`, and a `Clear Cache` button. Backing data in `ParticleSolverPrivate`: `std::map<int, CachedFrame>` keyed by frame, `std::mutex` for thread safety, `frameCacheHash` U64 sentinel for upstream-input invalidation, `frameCacheBytes` for memory accounting. Render path unchanged in A.
- **Phase B — wired into the render path**: `getParticleData(time)` now consults the multi-frame cache. (1) Hash invalidation — XOR of input0/input1 `getHash()` + own knob values (elasticity, friction, maxBounces, substeps); mismatch with stored `frameCacheHash` wipes the cache before simulating. (2) Exact-frame hit returns immediately (deep-copies state + `knownIDs` out, skips the integration loop entirely). (3) Cache miss finds the nearest cached frame F ≤ endFrame via `std::map::upper_bound`, restores from F, integrates from F+1 to endFrame, caches each integrated frame as it goes. Live status labels update on every miss. **No LRU eviction yet** — cache grows unbounded (capped manually via `Clear Cache` or natural `Max Cache (MB)` ignored). Phase C adds eviction.
- **Debug coloring (showCollisions tint) factored out** so the cache stores uncolored state. Toggling the knob no longer requires a cache flush.
- **Existing single-slot cache (`cachedData`/`cachedFrame`/`knownIDs`) preserved** — acts as the fast path when the previous call's time matches exactly.

### Completed (2026-05-24) — Animated Alembic + viewport lighting + camera default

- **ReadGeo + ReadAlembicArchive: animated vertex (deforming) meshes** — was loading sample 0 only, freezing on the rest pose. Both nodes now pre-load all vertex samples at file-open into per-entry caches; `getMeshData(time)` / `getMeshDataAt(idx, time)` memcpy the matching sample into `mesh->vertices` before returning. Topology stays constant across samples (the standard Maya/Blender/Houdini export). Archive time-to-sample mapping mirrors `getEntryWorldMatrix` (timeMode 0 per-frame + Frame Offset, timeMode 1 nearest source-time).
- **ReadGeo + ReadAlembicArchive: `setIsFrameVarying(true)`** — declared via new `getPreferredMetadata` override when the loaded file carries animated content (xform OR vertex samples). Without this, Scene3D never saw a time-varying upstream — it only checks knob animation via `inp->getHasAnimation()`, not embedded `.abc` data — so ScanlineRender's image cache froze on a single frame even with animated geo. CyclesRender always worked because it sets frame-varying on its own node; the 3D viewport bypassed the cache via direct `getMeshData(time)` calls. Both nodes also call `refreshMetadata_public(true)` after a load.
- **ReadGeo: user TRS knobs honored in ScanlineRender + Cycles + viewport** — was silently dropped (only `mesh->transform` was applied). Both `ScanlineRender::extractGeometry` and `SceneGraph` now compose `userTRS × embedded`, so animated `.abc` xforms still play through alongside user offsets.
- **3D viewport shaded mode on imported meshes** — was uniformly dark because `ViewportFaceLitFactor` assumed CCW-from-outside winding. Imported meshes have unpredictable winding (CW, CCW, mixed triangulated soups), so the cross-product face normal could point inward → N.L clamped to 0. Switched to two-sided `abs(N.L)` on the cross-product path; procedural primitives (Sphere/Card/Cube/Cyl) keep `ViewportLitFromVertexNormals` untouched.
- **Camera3DNode: V Aperture default matches project aspect** — was hardcoded 18.672mm (Academy 35mm), forcing users to click "Match Project Aspect" on every new camera. Default is now computed in `initializeKnobs` as `24.576 * (projectH / projectW)`, so a fresh Camera3D on a 1920×1080 project drops in at ~13.824mm and reports "Sensor aspect matches project" immediately. Fallback to 18.672mm when no project is available.

### Completed (2026-05-23) — Phase 3 GLSL/MRT migration + Shading Modes

- **ScanlineRender GLSL 3.3 + MRT pipeline** — fixed-function `glBegin`/`glEnd` mesh + particle paths retired. Single VAO/VBO/IBO + `kBeautyVert`/`kBeautyFrag` shader pair drives every geo draw; particle draws use a parallel `kParticleVert`/`kParticleFrag` pair. UVProject's STW projective texturing handled in-shader via `u_hasTexture == 2` branch.
- **6 per-pixel AOVs** — Depth (linear camera-space), World Position (reconstructed via inverse(MVP)), Normal (world-space), UV, Pref (object-space ref position), Velocity (screen-pixels-per-frame). Declared on plane -1 via `isMultiPlanar()` + `getComponentsNeededAndProduced`. MRT attachments allocated lazily per-AOV. AOV blend overridden to `GL_ONE / GL_ZERO` (replace) via `glBlendFunci` so values don't accumulate across overlapping fragments.
- **Particle AOVs** — Normal/UV/Pref/Velocity work for all four particle modes (Point/Disc/Sphere/Sprite + motion-blur stretch variants). Per-vertex AOV defaults set via a `fillAovs` lambda (normal = +fwd camera-facing, pref = particle world pos, velocity = per-frame displacement). Sphere static overrides normal/pref with real per-vertex sphere values; Sprite static overrides UVs with quad-corner layout. Depth/WorldPos for particles is by-design only contributed by static Sphere (other modes disable depth writes for translucency). Motion-blur stretch is documented as beauty-only — for AOV-correct motion blur use Motion Samples > 1.
- **Shading modes** — new `Shading Mode` knob on ScanlineRender (default Shaded). Shaded does per-pixel N.L diffuse + 0.15 ambient against a `Light3D` if connected, otherwise a camera-relative headlight (Maya default convention). Flat preserves the legacy unlit behavior. Wireframe renders solid white GL_LINES derived from triangle indices.
- **3D viewport shading parity** — `Viewport3D` adds `eFlat` to `ShadingMode` enum (legacy unlit). `eShaded` + `eShadedWire` now compute per-face flat N.L using averaged per-vertex normals on primitives (Sphere/Card/Cube/Cylinder — winding-agnostic) and cross-product face normals on ReadGeo/Alembic (CCW-from-outside assumption). Light is camera-locked top-right-eye, orbits with viewer.

### Completed (2026-04-08)

- **ReadVDB OpenVDB support enabled** — `NATRON_HAVE_OPENVDB` defined under `NATRON_CYCLES` build. VDB grids load directly via `VDBImageLoader` (no dense conversion).
- **ReadVDB PrincipledVolume fire rendering** — density, temperature, flame, color grids bound to Cycles PrincipledVolumeNode. Absorption color, density/temperature remap curves (FloatCurveNode). Defaults dialed for EmberGen/Houdini fire VDBs.
- **ReadVDB viewport wireframe bbox** — dynamic bounds from `getVDBBounds()` instead of hardcoded cube. Cached per resolved frame path.
- **Volume3D rotation** — Rotate X/Y/Z knobs added, SceneGraph reads them into `buildTRS()`. Also added stepSize and volumeBounces knobs.
- **Cycles CPU device for NanoVDB** — explicit CPU device selection required for volume rendering. Without it, volumes render empty.

### TODO

- ReadGeo/ReadAlembicCamera require Alembic library (optional, not tested)
- ScanlineRender shadows not implemented
- Light3D shadow ray marching is functional but slow for dense volumes
- Volume shader workflow still WIP — needs more iteration on user-facing controls

---

## Particles

**Status: Phase 2 complete (13 nodes). Solver architecture refactored. Collision with geometry working.**

### Architecture (2026-04-06 refactor)

- **Force nodes are stateless** — `applyForce()` modifies velocities in-place, no cached positions. Viewing from a force node shows emitter positions with velocity tweaks (preview only, no accumulation).
- **ParticleSolver is the solver** — walks upstream with `collectUpstreamForces()` to find the emitter and all force nodes. Runs the single simulation loop each frame: spawn → forces → integrate → collide → expire. Only node that owns position/velocity state.
- **Works without geo** — if no geometry is connected to the `geo` input, ParticleSolver acts as a pure solver (forces + integration, no collision). Always put ParticleSolver at the end of the chain.
- **OBB collision** — reads rotateX/Y/Z from connected Cube3D, transforms particles into local space for AABB test, transforms back. Standard technique (Unity/Unreal/Blender).
- This matches the standard pattern used by Blender, Unity, Unreal, and Houdini. See `Research_Particle_Sim_Loop.md`.

### Known Issues

- **Force preview is velocity-only** — viewing from a force node (e.g. Gravity) shows emitter positions, not accumulated force positions. Must view from ParticleSolver for proper simulation.
- **Node renamed** — ParticleCollide → ParticleSolver (2026-04-06). Plugin ID is now `ParticleSolver`.
- **Animated colliders snap per-frame, not per-substep** — `applyCollision` is called per substep but with frame-level time. A keyframed-rotating Cube3D collider effectively uses the frame-N pose for all substeps. Visible as "popping" only on fast-rotating colliders. Fix would be `applyCollision(p, frame + sub/numSubsteps, dt)` plus per-substep knob caching. Low priority.
- **Per-particle knob reads in `applyCollision`** — 10 knob lookups per particle per substep per frame on the collision geo. At 10k particles × 4 substeps = 400k knob reads/frame. Should hoist the reads outside the inner loop. Perf, not correctness.

### Completed (2026-04-06)

- **Solver architecture refactor** — force nodes stateless, ParticleSolver owns simulation loop. Bounced velocity persists correctly (particles roll off surfaces during playback).
- **OBB collision** — rotation support for Cube3D colliders (inverse-transform to local space)
- **Show Collisions debug** — checkbox tints collided particles red
- **Removed built-in shape knobs** — no more Plane/Box/Sphere dropdown. Collision shape comes from connected Cube3D/Sphere3D geo.
- **Collision functions** — `bounceParticle`, `rayAABB`, `collideGeoBox`, `collideGeoSphere`, `pushOutOfBox`, `pushOutOfSphere`
- **`prevPx/prevPy/prevPz`** on Particle struct, `size` knob fix
- **Shiboken crash recovery**
- **ParticleCollide → ParticleSolver rename** — node, class, plugin ID, all references
- **ParticleSpawn "On Collision" working** — Emitter → Gravity → Solver (Cube3D geo) → Spawn (On Collision) → Merge pipeline tested and working
- **ReadAlembicTransform** — reads IXform (null/locator) from Alembic files. Dropdown to select transform, FPS knob, frame offset. Outputs animated translateX/Y/Z, rotateX/Y/Z, scaleX/Y/Z.
- **ParticleEmitter transform input** — new "transform" input (input 1). Connect ReadAlembicTransform directly — emitter position and emit direction automatically follow the null. No expression linking needed.
- **Substeps knob** on ParticleSolver (default 4, range 1-32)
- **Full particle node audit** — all 12 nodes clean, no issues found
- **3D viewport axis handle** for ReadAlembicTransform — RGB axis cross + yellow diamond at null position, rotates with animation, gizmo suppressed (read-only)

### Completed (2026-04-07)

- **ScanlineRender particle modes** — Point, Disc, Sphere, Sprite + Additive/Over blend + global scale knob
- **ScanlineRender 4x MSAA** — multisampled FBO + blit-to-resolve pattern for proper anti-aliasing
- **Multi-sample motion blur (ScanlineRender)** — physically-accurate via sub-frame accumulation. Works on all particle modes and instances. Samples + Shutter knobs. Stretch cheat mode is mutually exclusive.
- **ParticleInstance** — instances Cube3D/Sphere3D geo at particle positions. Working in both ScanlineRender and CyclesRender.
- **Cycles particle instancing** — native Cycles instancing (shared ccl::Mesh, one ccl::Object per instance). Motion blur via set_motion() with 3 transform steps extrapolated from velocity.
- **maxBounces** — bounceCount on Particle struct, kills particle when exceeded
- **Color variance** — per-particle random color variation on emitter (deterministic by particle ID)
- **Sphere/instance smoothing** — bumped sphere tessellation (16×24 instance, 10×14 particle mode), disc segments (32), added back-face culling for 3D geo

### Completed (2026-05-22) — Audit pass: A1 / A2 / A3 fixes

- **A1: Guarded `dynamic_cast` on collision-geo knob lookups** — `ParticleSolver::applyCollision` and `ParticleEmitter::getParticleData` (transform input path) previously checked the `KnobIPtr` was non-null but blindly dereferenced the `dynamic_cast<KnobDouble*>` result. Future node types exposing `translateX` / `rotateX` etc. as non-`KnobDouble` would null-deref. Replaced inline casts with a `readDouble()` local helper that guards both checks.
- **A2: Threaded `dt` through `bounceParticle` / collide helpers** — at `Substeps > 1` (default 4), the post-bounce continuation displacement (`p.vx * remaining`) was using the full-frame velocity instead of scaling by the substep size. Particles overshot the bounce point by ×4 at default substeps — visible as a "spring" effect on fresh bounces. `bounceParticle`, `collidePlane`, `collideGeoBox`, `collideGeoSphere`, and `ParticleSolver::applyCollision` now all take `dt` and apply `p.vx * remaining * dt` for the continuation.
- **A3: Stopped resyncing `p.life` from the emitter in solver step 6** — the per-frame appearance-sync loop overwrote `p.life` with the emitter's value, undoing the kill that `bounceParticle` set when a particle settled (`speed < 0.0001f` → `p.life = p.age`). Settled particles accumulated indefinitely on collider surfaces. Now sync only `r/g/b/a/size`; `life` is assigned at emission and stays put.

### Still TODO

- **Material system redesign** — see `Research_Material_System.md`. Current state is further along than expected:
  - `Material3D` already exists as authoring node with 5 texture inputs
  - Cube3D etc. already have `mat` input (input 1) for direct Material3D connection
  - CyclesRenderer uses `MaterialProvider` to build shader graphs
  - ScanlineRender does NOT consume materials (raw image textures only)
  - **Gaps:** ParticleInstance is hardcoded orange, no AssignMaterial node, no Cycles shader caching, ScanlineRender doesn't do PBR
  - **Recommended: Hybrid (Option C)** — direct input for simple cases + AssignMaterial node for scene-wide/pattern-based
  - **Phase 1:** `resolveMaterial()` helper + `MaterialBindingTable` on MaterialProvider.h
  - **Phase 2 (biggest win):** Extend ParticleInstance to 9 inputs (4 geo + 4 mat + 1 master override). Precedence: `masterOverride > pairedMat > geo->getConnectedMaterial() > geo inline knobs`. Kill the orange hardcode. Add per-material shader cache in Cycles.
  - **Phase 3:** `AssignMaterial` node (scene passthrough + material input + name pattern). Downstream overrides upstream.
  - **Phase 4:** Face groups / collections / ScanlineRender PBR (deferred)
- **Per-instance color in Cycles shader** — use `ObjectInfoNode` to pipe per-particle color from `obj->set_color()` into the Principled BSDF base color (partial fix for the hardcoded orange, before full material system)
- **Particle caching** — simulation re-runs on every frame scrub (should cache per-frame)
- **Color ramp UI** — pick a gradient of colors for per-particle random sampling (see `Research_Particle_Color_And_MotionBlur.md`)
- **ReadAlembicTransform animation path** — draw the motion trail in the viewport
- **Mesh collision** — per-triangle ray intersection for Alembic geo (requires ReadAlembicGeo)
- **Vertex selection in 3D viewport** — click on mesh vertex (see `Research_Vertex_Selection_3DViewport.md`)
- **ParticleExpression** — per-particle scripting for custom forces/behaviors

---

## 3D Viewport

ImGuizmo-based viewport with orbit camera, translate/rotate/scale gizmos (W/E/R keys), undo support, light-type icons. Toolbar exposes: gizmo space toggle (world/local), Grid show/hide, **View** dropdown (look through any Camera3D / ReadAlembicCamera), **Shading** dropdown (Wireframe / Shaded / Shaded+Wire), and (NATRON_CYCLES builds) a Render button.

### Known Issues (Fixed)
- ~~Point cloud persists after deleting DeepToPoints node~~ — Fixed
- ~~No undo/redo for gizmo transforms~~ — Fixed: GizmoTransformUndoCommand

### Completed (2026-05-21)
- **Look-through camera** — pick any CameraProvider node from the View dropdown to drive the viewport. While looking through a Camera3D, `Alt+Left` orbit / `Middle` pan / `Alt+Right` dolly write back to the camera's translate/rotate knobs (Alembic cameras are read-only and skip this).
- **Camera gate** — when looking through a camera, the 3D draw is letterboxed to the camera's sensor aspect so the wireframe matches the ScanlineRender output bit-perfect. A thin warm-orange outline marks the gate edge.
- **Shading dropdown** — Wireframe / Shaded / Shaded+Wire (default). Meshes render as solid grey + edges by default. Shapes carrying textures (Sphere3D/Cube3D/Card3D/Cylinder3D) still display them in Shaded / Shaded+Wire; Wireframe suppresses textures for a clean schematic view.

### TODO
- Selection highlight could be more visible
- Performance with very large point clouds (>10M points) untested
- Tumble-pivot indicator (small dot at orbit centre while orbiting) — Maya/Blender convention
- "Show Camera Gate" toggle to hide the orange outline when not wanted

---

## Cycles Renderer

CyclesRender node with path tracing, PBR materials, lights, animation. Optional build with `-DNATRON_CYCLES=ON`.

### Files
- `Engine/Dev/Cycles/CyclesRender.h/cpp` — Natron node interface
- `Engine/Dev/Cycles/CyclesRenderer.h/cpp` — Cycles bridge (scene sync, materials, lights, volumes)
- `patches/cycles-mingw.patch` — 2 MinGW fixes for upstream Cycles source
- `App/CMakeLists.txt` — Cycles library linking (10 Cycles libs + 17 deps)

### Completed (2026-04-08)

- **PrincipledVolume VDB rendering** — ReadVDB grids loaded via `VDBImageLoader`, bound to Cycles standard attributes (density/temperature/flame/color). PrincipledVolumeNode with ValueNode density (never `set_density()` — blocks attribute reads). FloatCurveNode remap for density and temperature.
- **Volume3D procedural shader** — sphere/box shapes via Cycles shader graph (TextureCoordinate → shape math → ScatterVolume + AbsorptionVolume). No dense ccl::Volume needed.
- **Explicit CPU device** — required for NanoVDB volume support. Set automatically in session creation.

### TODO
- GPU rendering (CUDA/OptiX) — not built (see Linux follow-ups in My TODO; Windows needs an MSVC kernel step)
- ~~Deep EXR output~~ — DONE 2026-07-26 (Blender PR #154410 port, see My TODO Done)
- Viewport rendered mode (live progressive) — future phase
- Volume shader workflow WIP — absorption/scatter/blackbody/remap exposure needs iteration

### Known Issues

- **Morph-target (shape-key / blend-shape) assets render blank in Cycles — DISTANCE-DEPENDENT** —
  isolated 2026-10-17, deferred by user decision (do NOT patch Cycles for now — this is the
  handoff note for whoever picks the Cycles side up). Known state after the 10-17 bisect
  (GLB surgery via `make_glb_variants*.py`, probes `readgeo_glbvar*_probe.py`,
  `readgeo_ab_probe.py`, `readgeo_dist_probe.py`, `readgeo_caminside_probe.py`):
  - AnimatedMorphCube.glb ("k") renders and animates correctly in the 3D viewport (GL) AND via
    ScanlineRender — the ReadGeo mesh data is correct end-to-end. Cycles is the only consumer
    that loses it.
  - **Distance-dependent**: k renders with the camera at <=1.5 m (inside / near-wall views
    confirmed by pixels), ZERO pixels at 6 m — on independent fresh rigs. Non-morph cubes at
    the same distance render fine.
  - The ccl scene holds the k object with sane bytes after sync (NATRON_DEBUG_SC scene walk:
    24 verts +-1, no NaN, bbox sane, 12 triangles in-range, identity tfm, vis=0xFFFFFFFF, pass
    executes, CPU device): the triangles never intersect rays from any angle while sitting in
    the scene graph. The poison is inside Cycles' geometry/BVH/device processing — not visible
    from Natron's sync walk.
  - Ruled out one-by-one (variant still black unless noted): TANGENT attr, morph targets +
    weights animation themselves, material, POSITION accessor min/max, Reverse Normals,
    winding + the w=0 rotation quat (proper rotation), small-verts x big-scale numerics,
    the face-color shader chain (`NATRON_GEOIO_NO_VCOL=1` still black), and session/init races
    (same-process A/B with BoxAnimated: box renders, k does not).
  - Next steps for the Cycles side: (a) instrument Cycles' geometry/BVH path — dump
    Mesh::triangles post-update, or compare a working mesh attribute-by-attribute at the ccl
    level; (b) test another Khronos morph sample, or a hand-rebuilt cube with k's exact values
    but morphcube's arrangement; (c) the close-camera repro (<=1.5 m) is a useful knob.
  - Note for rig authors: `readgeo_dist_probe.py` also showed that camera knob changes AFTER a
    render don't re-sync in CyclesRender — create cameras at their final position.
  - UPDATE 2026-10-18: user GUI pass with the rebuilt exe — AnimatedMorphCube.glb now renders
    in 3D viewport, ScanlineRender AND CyclesRender; the morph-weight override path is ALSO
    user-verified (Use File Morph Weights off + dragging the weight knobs, both nodes, all
    three render paths). The earlier "always blank" observation was confounded by a stale
    staged exe (the session's recurring 06-install gotcha); the distance-dependence reported
    on 10-17 may still be real but is unconfirmed against the current build. If a blank Cycles
    render of a morph asset reappears, re-check camera distance + exe freshness first, then
    this entry applies as written.

- **Two Cycles render-path defects (GUI sessions, isolated 2026-10-21 while verifying the
  glTF ORM/normal material wiring on the cobra asset)** — probes in
  `tools/geoio-tests/mcmp_cycles_*.py`:
  - **Writer/`renderBlocking` path renders pure black** with a correctly connected scene
    (Scene3D → CyclesRender → Writer; scene, light, camera verified by the viewer path
    rendering the same graph). PNG comes out 0.00 mean luma, no stderr errors. This is the
    long-standing "zero-sample flood" — reproduce headless with `NatronRenderer` too.
    The interactive **viewer** path renders the same graph fine, so the defect is in the
    offline render/batch path (CyclesPassRender / multipass tile handling), not in scene sync
    or materials. Trail: `CyclesRenderer.cpp` multipass ~3088, driver tiles ~140-190,
    `CyclesPassRender.cpp` ~247. UPDATE 2026-10-22: the mixamo writer path with the CURRENT
    staged engine produces a normal textured PNG (`writer_sc2.py` → `wr_sc.png`) using
    `app.createWriter(path)` + two wired Light3D + camera at render time — so the generic
    writer path is fine; re-confirmed late same day after a FULL rebuild + fresh 06-install
    (`arc_single.py` → `arc_f249.png` / 256 spp, no black flood). The earlier "black" results
    tonight were a stale `Natron-install\Renderer` staging artifact — see the mixamo entry at
    the top of this file. If the cobra repro still goes black, the defect is in that graph's
    specifics, not the generic writer path.
  - **Viewer Cycles engine goes stale after its first render** — subsequent scene/knob changes
    (tree swaps, light changes, material edits) and even Viewer input disconnect/reconnect do
    not restart the render; the pane keeps showing the first completed frame. Creating a NEW
    Viewer node connected to the CyclesRender node renders fresh (the workaround used for the
    material A/B/C verification). Likely a missing invalidation/re-render trigger from graph
    changes into the viewer-side Cycles session.

---

## LensFlare3D

**Status: Not ported yet.** Steps 1-5 done in old project (glow, ghosts, starburst, streak, halo, depth occlusion). Steps 6-8 remaining (deep occlusion, GPU rendering, polish).

---

## UI Overhaul

**Status: Mostly ported.** Applied:
- Node width 80→100, corner radius 5px, gradient backgrounds
- Yellow selection highlight, thicker wires (3px)
- Wider spinboxes, muted yellow slider default color
- Dark grey QLineEdit borders

### Remaining Issues
- **Slider handle color** may appear teal instead of yellow on first run — the Settings default is set to `(0.71, 0.63, 0.31)` but cached user preferences may override it. User can change in Edit → Preferences → Appearance → Colors.
- **OFX plugin icons** not showing on nodes (Grade, Blur, etc.) — the `Resources/` directory is missing from the OFX bundle. Need to copy icon files from openfx-misc source into `Misc.ofx.bundle/Contents/Resources/`.
