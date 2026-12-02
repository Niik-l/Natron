# Vendored tinyusdz — source, patches, build configuration

Read-only USD support (`ReadGeo`) links a pinned static copy of tinyusdz.

- Upstream: https://github.com/lighttransport/tinyusdz
- Ref: `release`, commit `a597ae4f5cd641bef421843efc65eb962f9cfcbf` (2026-11-20)
- License: Apache-2.0 (see `LICENSE`)
- Vendored subset: `CMakeLists.txt`, `LICENSE`, `cmake/`, `schema/`, `src/`
  (tests, examples, benchmarks, docs and third-party media are not copied).

## Local patches (re-apply these when bumping the pin)

1. `CMakeLists.txt` — the MinGW big-object flag was written as two comma
   arguments (`-Wa, -mbig-obj`), which GCC rejects. Use a single flag:

   ```
   -Wa,-mbig-obj
   ```

   (Search for `mbig-obj`; it appears in both the object and final-library
   compile-option blocks.)

2. `src/value-types.hh` — add `#include <cstdint>` to the standard-header
   block. GCC 15 / MinGW does not pull `uint32_t`/`uint8_t` in transitively
   (MSVC and older Linux toolchains did), which otherwise fails the whole
   library with "`uint32_t` does not name a type".

3. `src/prim-reconstruct.cc` — `ReconstructPrim<DomeLight>` never parses the
   UsdLux `inputs:texture:file` asset, so `DomeLight::file` always stays empty
   even when the USD authors an HDRI. Add:

   ```
   PARSE_TYPED_ATTRIBUTE(table, prop, "inputs:texture:file", DomeLight, light->file)
   ```

   This feeds Natron's `ReadGeo` Import Lights path, which maps it to the
   `Light3D` Environment Map knob.

## Natron-side build configuration

`Natron/libs/CMakeLists.txt` adds the subdirectory only when
`NATRON_HAVE_USD` is ON, and forces a static build:

- `TINYUSDZ_BUILD_SHARED_LIBS OFF` → target `tinyusdz_static`
- `TINYUSDZ_WITH_MODULE_USDA_READER ON`, `TINYUSDZ_WITH_MODULE_USDC_READER ON`
- writers, tydra, glTF/OBJ/FBX/voxel/Mtlx IO, OpenSubdiv, EXR/TIFF/ColorIO,
  audio, JSON, C API, PXR compat, Python and tests all OFF

Note: at this pin the writer/Mtlx/OBJ source files are in tinyusdz's
unconditional `TINYUSDZ_SOURCES` list, so the corresponding options only
change compile definitions; the unused objects are not pulled into the final
link.
- `TINYUSDZ_NO_WERROR ON` — vendored code is not warning-clean under MinGW GCC
- `TINYUSDZ_CXX_EXCEPTIONS ON` — tinyusdz disables exceptions by default on
  non-MSVC, but its Win32 virtual-memory path throws `std::runtime_error`

Natron includes `${PROJECT_SOURCE_DIR}/libs/tinyusdz/src` itself (the
library's include directory is PRIVATE) and links `tinyusdz_static`.
