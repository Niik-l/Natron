#!/usr/bin/env bash
# Run every phase in order.  Edit config.sh first.
#   ./build-all.sh            # everything, into dist/Natron.app + dist/Natron.dmg
#   JOBS=4 ./build-all.sh     # fewer compile jobs
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$HERE/config.sh"

PHASES=(00-deps 01-sources 02-openpgl 03-cycles 04-natron 05-plugins 06-bundle)
mkdir -p "$HERE/logs"
START=$(date +%s)
for ph in "${PHASES[@]}"; do
  printf '\n\033[1;35m==================== %s ====================\033[0m\n' "$ph"
  if ! bash "$HERE/$ph.sh" 2>&1 | tee "$HERE/logs/$ph.log"; then
    printf '\n\033[1;31mFAILED at %s — see %s/logs/%s.log. Phases are idempotent: fix and re-run ./%s.sh or ./build-all.sh.\033[0m\n' \
      "$ph" "$HERE" "$ph" "$ph"
    exit 1
  fi
done
printf '\n\033[1;32mALL PHASES COMPLETE in %ss\033[0m\n' "$(( $(date +%s) - START ))"
echo "Bundle:  $DIST_DIR/Natron.app"
echo "Disk image: $DIST_DIR/Natron.dmg"
echo "Launch:  open $DIST_DIR/Natron.app    (self-contained; no env vars, no /Library/OFX)"
