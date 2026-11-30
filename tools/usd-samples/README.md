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

## Test

```bat
Natron-install\Renderer\NatronRenderer.exe Natron\tools\usd-samples\usd_read_test.py
```

The test imports every asset in both Output Single Mesh modes, checks the
`info` line (format tag, parts/verts/faces, UVs, material presence, mesh
entry count) and prints `USD RESULT DONE_OK` on success. Assets are read from
`tools/geoio-tests/assets`; set `NATRON_USD_ASSETS` to point elsewhere.
