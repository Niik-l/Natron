# USD smoke-test corpus

Tracked generator for the local ReadGeo USD test assets. The generated files
are **not** committed — they go into `tools/geoio-tests/assets/`, which is
gitignored (same policy as the existing glTF/FBX/OBJ/ABC fixtures).

## Generate

Blender 4.x or 5.x:

```bat
blender -b --factory-startup --python Natron\tools\usd-samples\make_usd_samples.py
```

Optional output directory after `--`:

```bat
blender -b --factory-startup --python make_usd_samples.py -- D:\usd-assets
```

The script writes `usd_manifest.json` next to the assets, recording each
file's expected single-mesh `parts` / `verts` / `faces` counts. The smoke test
reads that manifest.

## Assets

| File | Purpose |
| --- | --- |
| `usd_cube.usda` / `.usdc` / `.usdz` | Same cube+material in ASCII crate, binary crate and zipped USDZ (format dispatch). |
| `usd_cube.usd` | Byte copy of the `.usda` (tests the bare `.usd` extension; tinyusdz detects the format by magic, not extension). |
| `usd_zup_cube.usda` | Blender export with `upAxis="Z"`; cube lifted along +Z so the Z-up→Y-up root conversion is visible in a render. |
| `usd_nested.usda` | Two cubes under nested Xform empties and two materials (hierarchy + material de-duplication). |
| `usd_nomat.usda` | Cube with no material (ReadGeo should report "no material"). |
| `usd_anim_cube.usda` | **Hand-authored** (no Blender on the build box): Y-up, `startTimeCode 1`/`endTimeCode 24`, `timeCodesPerSecond 24`; a `Mover` Xform with `xformOp:translate.timeSamples` (0→5 on X) and a Cube whose `points.timeSamples` lift the top face, plus static `st`. Exercises Phase 2 animation (xform + points), reported as `| anim` and `~23f anim`. Manifest marks it `"anim": true`. |
| `usd_camera_lights.usda` | **Hand-authored** (no Blender): one cube+material plus a `Camera` and four UsdLux lights (`SphereLight`, `DistantLight`, `RectLight`, `DomeLight`). Exercises the Import Cameras / Import Lights buttons (rest transform + lens honored; light type/color/intensity mapped). |

## Animation probe

`Natron\tools\geoio-tests\probe_usd_anim.py` renders the animated fixture at
two frames in one process (Cycles `FastRenderMode`) and compares PNG CRCs —
`crc_changed=1` proves the per-frame resolution. With
`NATRON_DEBUG_GEOIO=1` the evaluator also dumps `[GEOIO-USD-EVAL] srcTime=…
tc=… nodeSig=… vertSig=… verts=…` per frame so the time mapping is visible.

## Cameras / lights import

`Natron\tools\usd-samples\usd_camlight_test.py` loads `usd_camera_lights.usda`
and triggers the node's **Import Cameras** / **Import Lights** buttons. It
checks that one `Camera3D` per `UsdGeomCamera` and one `Light3D` per UsdLux
prim are created with the file's rest world transform (translate/rotate),
camera lens (focal length + apertures), light type/color/intensity, and that a
single `Scene3D` labelled `USD_Scene_<node>` gathers the ReadGeo plus the new
objects. Prints `USD CAMLIGHT RESULT DONE_OK` on success.

Notes (tinyusdz quirks handled by the importer): `RectLight` is detected by
prim type NAME (the parser assigns it an out-of-range type-id) and falls back
to default size; `DistantLight` also comes through as a correct type but with
an empty element name, so its node gets a synthesized `USD_Light_N` label.
Lens values authored in scene units (e.g. classroom: focal 0.25, hAp 0.32,
vAp 0.18) are re-expressed on a standard 24.576 mm film back preserving the
focal/aperture ratio (same FOV), so classroom imports 19.2 / 24.576 / 13.824 mm
(realistic; the Camera3D knobs clamp below 1 mm). When more cameras +
lights than one Scene3D can hold are imported, they are grouped under nested
Scene3D nodes that feed the tagged top scene (unbounded capacity, nothing
dropped).

## Materials / textures

`usdFillMaterial` follows the `UsdPreviewSurface` input connections to
`UsdUVTexture` shaders: diffuse, roughness/metallic (packed MR when both share
a file) and opacity/alpha; asset references resolve against the USD file's
directory. So external `textures/*` folders render instead of falling back to
flat scalar colors. Materials with only scalar factors still import their
diffuse/roughness/metallic/ior values. USD normal maps are intentionally NOT
imported yet (some assets wire AO/roughness images into `inputs:normal`, which
produced sharp black shading artifacts).

## Re-build Materials (shared parse)

`Natron\tools\usd-samples\usd_rebuildmaterials_test.py` loads a multi-part USD in
object-hierarchy mode and triggers **Re-build Materials**. The per-part
`ReadGeo` copies are seeded from the parent's single parse
(`ReadGeo::adoptSharedArchivePart`) instead of re-reading the file N times, so
large scenes (e.g. a 782-mesh Classroom USD) no longer re-parse per part. The
test checks the copies carry the right part (1 part / 8 verts / 6 faces), have
Bake Transforms forced on, and that a `Group3d_RebuiltMaterials_*` root was
built. Rebuilt parts are static (rest pose).

## Test

```bat
Natron-install\Renderer\NatronRenderer.exe Natron\tools\usd-samples\usd_read_test.py
```

The test imports every asset in both Output Single Mesh modes, checks the
`info` line (format tag, parts/verts/faces, UVs, material presence, mesh
entry count) and prints `USD RESULT DONE_OK` on success. Assets are read from
`tools/geoio-tests/assets`; set `NATRON_USD_ASSETS` to point elsewhere.
