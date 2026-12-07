# mac-build — build Natron on macOS

Phase scripts for the macOS port, in the same shape as `tools/win-build/`.
Every phase is idempotent; `build-all.sh` runs them in order and logs each one
to `logs/`.

```sh
tools/mac-build/build-all.sh
# -> dist/Natron.app + dist/Natron.dmg
```

## Requirements

- macOS 14 or newer with the Xcode command line tools (`xcode-select --install`)
- **Miniforge3**, not Homebrew: Intel macOS is a Tier-3 Homebrew platform
  (source-only builds, and parts of this stack want full Xcode.app)
- ~20 GB free disk (the Cycles build tree alone is ~4 GB)
- Network access for the pinned sources

## Phases

| Phase | What it does |
|---|---|
| `00-deps` | conda env from `environment-macos.yml`, C++ Alembic 1.8.8, flat Imath headers |
| `01-sources` | Cycles / openfx-io / openfx-misc at pinned refs, wgpu-native v27 |
| `02-openpgl` | OpenPGL v0.7.0 into `../openpgl-install`, dylibs symlinked into the env |
| `03-cycles` | Cycles static libs (CPU, deep output, OpenSubdiv, path guiding) |
| `04-natron` | configure + build `build-mac/App/Natron.app` |
| `05-plugins` | openfx-io + openfx-misc, as `.ofx.bundle` |
| `06-bundle` | OCIO configs, `tools/macos-bundle.py`, `tools/macos-dmg.sh` |

## Layout

The scripts expect the Natron checkout and its sibling builds to share a parent
directory (`../cycles`, `../openfx-io`, `../openfx-misc`, `../wgpu`,
`../openpgl-install`).  That is how the verified tree was laid out.  Override
with `NATRON_ROOT=/some/other/dir`.

## Configuration

`config.sh` is the only file to edit: job count, feature switches
(`WITH_CYCLES`, `WITH_FASTVOLUME`, `WITH_OPENPGL`), deployment target and the
pinned refs.

## Things that are easy to get wrong

- **`WITH_CYCLES_DEVICE_METAL=OFF` is not optional.** The fork's deep port adds
  `uint64_t deep_sample_counts_ptr` to the kernel struct and the Metal backend
  fails on `MTLDataType_uint64_t`.  It would not help anyway: `CyclesRenderer`
  selects devices with `DEVICE_MASK_CUDA` only, so there is no Metal path to
  reach.  macOS Cycles is CPU.
- **14.0 deployment target everywhere.** A bundle that mixes 26.0 dylibs looks
  fine on the build machine and dies on anything older.  Verify with
  `otool -l` over `Contents/Frameworks`.
- **openfx-misc is a fork branch.** Its macOS link fixes
  (`-Wl,-exported_symbols_list`, dropping `-bundle` for CImg) are not upstream.
- **Rebuilding with Cycles after a non-Cycles configure** needs the AUTOMOC
  cache cleared or the new `Engine/Dev/Cycles/*.cpp` fail on missing
  `moc_CyclesRender*.cpp` — `04-natron.sh` does this automatically.
- **Timing:** Cycles is the long phase (~40–60 min on 4 cores), Natron ~20 min,
  OpenPGL ~5 min.
