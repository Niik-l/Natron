# =====================================================================
# mac-build — configuration.  EDIT THIS FILE, then run ./build-all.sh
# (macOS 14+, Xcode command line tools, Miniforge3 for your CPU)
# =====================================================================

_CFG_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# The Natron checkout this script lives in, and the directory holding its
# sibling builds (cycles/, openfx-io/, openfx-misc/, openpgl/, wgpu/, ...).
# Override NATRON_ROOT if your dependencies live somewhere else.
NATRON_DIR="${NATRON_DIR:-$(cd "$_CFG_DIR/../.." && pwd)}"
NATRON_ROOT="${NATRON_ROOT:-$(cd "$NATRON_DIR/.." && pwd)}"

BUILD_DIR="${BUILD_DIR:-$NATRON_DIR/build-mac}"
DIST_DIR="${DIST_DIR:-$NATRON_DIR/dist}"

MINIFORGE="${MINIFORGE:-$HOME/miniforge3}"
CONDA_ENV_NAME="${CONDA_ENV_NAME:-natron}"
CONDA_ENV="$MINIFORGE/envs/$CONDA_ENV_NAME"

# One floor for every component, so a single bundle runs on macOS 14/15/26.
# Do not raise it per-component: the bundler and the release notes assume 14.0.
DEPLOYMENT_TARGET="${DEPLOYMENT_TARGET:-14.0}"

# What goes into the app.  None of it needs a GPU toolchain: Natron's
# CyclesRenderer selects devices with DEVICE_MASK_CUDA only, so the macOS
# build is CPU Cycles regardless.
WITH_CYCLES=1         # CyclesRender: CPU path tracing + deep + OpenSubdiv + guiding
WITH_FASTVOLUME=1     # SplatRender, FastVolumeRender, LensDefocus GPU (wgpu/Metal)
WITH_OPENPGL=1        # Cycles path guiding (phase 02 builds the library)

CYCLES_DIR="$NATRON_ROOT/cycles"
CYCLES_BUILD_DIR="$CYCLES_DIR/build"
OPENPGL_PREFIX="$NATRON_ROOT/openpgl-install"
WGPU_DIR="$NATRON_ROOT/wgpu"
OPENFX_IO_DIR="$NATRON_ROOT/openfx-io"
OPENFX_MISC_DIR="$NATRON_ROOT/openfx-misc"

JOBS="${JOBS:-auto}"             # "auto" = sysctl -n hw.ncpu
NATRON_JOBS="${NATRON_JOBS:-}"   # empty = JOBS, capped at 8 (moc/autogen race)

# ---- Source refs -----------------------------------------------------
# The macOS work lives on branches, not tags — see patches/macos/README.md.
CYCLES_REPO="https://github.com/alejandroua/cycles.git"
CYCLES_REF="macos-debug"          # 5e561ff: NanoVDB 32.x fix + NATRON_*_DEBUG reports
OPENFX_MISC_REPO="https://github.com/alejandroua/openfx-misc.git"
OPENFX_MISC_REF="macos"           # 2f0629fc: -Wl,-exported_symbols_list, no -bundle
OPENFX_IO_REPO="https://github.com/NatronGitHub/openfx-io.git"
OPENFX_IO_REF="407918b0ae12e1644c9b789f80a5a2aae2d322a6"
OPENPGL_VERSION="v0.7.0"
WGPU_VERSION="v27.0.4.0"
ALEMBIC_VERSION="1.8.8"
OCIO_CONFIGS_TAG="Natron-v2.4"
