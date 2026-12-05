# usdhelper — OpenUSD (pxr) → Natron neutral archive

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

## Natron integration (opt-in, Phase 1)

Set the environment before launching Natron/NatronRenderer:

```powershell
$env:NATRON_USD_OPENUSD = "1"
$env:NATRON_USD_HELPER_PY = "<python.exe>"
$env:NATRON_USD_HELPER_SCRIPT = "...\Natron\tools\usdhelper\usdhelper.py"
$env:NATRON_DEBUG_GEOIO = "1"   # optional: prints the helper's report
```

`ReadGeo`/`GeoArchiveRuntime` then runs the helper for `.usd*`, parses the
`.usdarc`, and falls back to tinyusdz if the helper is missing or fails. The
helper runs as a child process with `PYTHONHOME`/`PYTHONPATH` cleared (Natron's
embedded Python would otherwise break a different interpreter).

## Verification (2026-12-05)

Through Natron (helper enabled):

| Scene | Result |
|---|---|
| `usd_cube.*` fixtures | all static legs pass (17/18; only the anim leg fails — v1 is static) |
| `city` (PointInstancer) | `nodes=2 meshes=8`, `instancers=1`, `instances=40000`, info `USD` |
| `classroom` | `nodes=1869 meshes=894`; single `894 parts, 609142 verts` (incl. 112 curves) |
| `humanfemale` | `89 parts, 73664 verts` (exact match to Blender truth) |

## v1 limits

Static sample only (no animation samplers), `UsdSkel` rest pose, curves
tessellated to 4-sided tubes, deeper `UsdShade` deferred. Native instancer data
is parsed into `GeoArchiveResult::instancers`; the consumer-side rendering
(SceneGraph/ScanlineRender/Cycles/Viewport) is the next phase.
