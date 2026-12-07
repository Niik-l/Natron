# Shared helpers, sourced by every phase script.  Not run directly.

log()  { printf '\n\033[1;36m[%s]\033[0m %s\n' "$(date +%H:%M:%S)" "$*"; }
ok()   { printf '\033[1;32m  OK  %s\033[0m\n' "$*"; }
warn() { printf '\033[1;33m  !!  %s\033[0m\n' "$*" >&2; }
die()  { printf '\033[1;31m  XX  %s\033[0m\n' "$*" >&2; exit 1; }

jobs_n() {
  if [ "${JOBS:-auto}" = "auto" ]; then sysctl -n hw.ncpu; else printf '%s' "$JOBS"; fi
}
natron_jobs_n() {
  local j; j="$(jobs_n)"
  if [ -n "${NATRON_JOBS:-}" ]; then printf '%s' "$NATRON_JOBS"
  elif [ "$j" -gt 8 ]; then printf '8'     # cap moc/autogen race exposure
  else printf '%s' "$j"; fi
}

require_macos() {
  [ "$(uname -s)" = "Darwin" ] || die "mac-build runs on macOS only"
  xcrun --find clang >/dev/null 2>&1 || die "Xcode command line tools missing — run: xcode-select --install"
}

# The conda env supplies every library; keep it first on PATH and tell CMake.
use_env() {
  export PATH="$CONDA_ENV/bin:$PATH"
  export PKG_CONFIG_PATH="$CONDA_ENV/lib/pkgconfig"
  export CMAKE_PREFIX_PATH="$CONDA_ENV"
  export MACOSX_DEPLOYMENT_TARGET="$DEPLOYMENT_TARGET"
  # shiboken's bundled libclang does not inherit CMake's sysroot; without SDKROOT
  # it cannot find libc++ and dies with "<cstddef> tried including <stddef.h>".
  export SDKROOT="$(xcrun --show-sdk-path)"
  export CC="$(xcrun --find clang)"
  export CXX="$(xcrun --find clang++)"
  export QT_API=pyside6              # helps qtpy pick the Qt6 binding
}

# clone_at <url> <ref> <dir> — shallow clone/update of a branch, tag or full sha.
# Idempotent: a re-run re-fetches the same ref and detaches at it.
clone_at() {
  local url="$1" ref="$2" dir="$3"
  if [ -d "$dir/.git" ]; then
    log "updating $(basename "$dir") ($ref)"
    git -C "$dir" fetch --depth 1 origin "$ref" || die "cannot fetch $ref from $url"
  else
    log "cloning $(basename "$dir") ($ref)"
    git init -q "$dir"
    git -C "$dir" remote add origin "$url"
    git -C "$dir" fetch --depth 1 origin "$ref" || die "cannot fetch $ref from $url"
  fi
  git -C "$dir" checkout -q --detach FETCH_HEAD
  ok "$(basename "$dir") @ $(git -C "$dir" rev-parse --short HEAD)"
}
