#!/usr/bin/env bash
# Refresh the vendored Noctalia UI library from a local checkout.
#
# Usage: scripts/sync-noctalia-ui.sh [path-to-noctalia/lib]
set -euo pipefail

ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
SOURCE="${1:-$HOME/Projects/kineticwe/shell/noctalia/lib}"
DEST="$ROOT/vendor/noctalia-ui"

if [[ ! -d "$SOURCE" ]]; then
  echo "error: source not found: $SOURCE" >&2
  exit 1
fi

rm -rf "$DEST"
cp -a "$SOURCE" "$DEST"
printf 'Vendored from Noctalia 5.6.0 (kineticwe fork):\n  %s\n\nKeep this tree byte-identical to the upstream lib/ directory.\nRun scripts/sync-noctalia-ui.sh to refresh it.\n' "$SOURCE" > "$DEST/VENDORED.md"
printf '5.6.0\n' > "$DEST/VERSION"

echo "Synced $DEST"
