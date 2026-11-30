#!/usr/bin/env bash
# Build umbriel-settings and install it into the user's Nix profile.
#
# This script deliberately uses Nix only. It never runs meson directly and
# never installs into /usr or ~/.local.
set -euo pipefail

ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
cd "$ROOT"

PROFILE_ARGS=()
if [[ -n "${UMBRIEL_SETTINGS_PROFILE:-}" ]]; then
  PROFILE_ARGS=(--profile "$UMBRIEL_SETTINGS_PROFILE")
fi

# Make the current worktree visible to the path flake even before the first
# commit. Nix only sees tracked files for path flakes in a git repository.
if git -C "$ROOT" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
  git -C "$ROOT" add -A
fi

echo "==> building umbriel-settings"
nix build --print-build-logs "path:$ROOT#umbriel-settings" "$@"

echo "==> installing into the Nix profile"
if nix profile list "${PROFILE_ARGS[@]}" 2>/dev/null | grep -q 'umbriel-settings'; then
  nix profile remove "${PROFILE_ARGS[@]}" umbriel-settings
fi
if nix profile add --help >/dev/null 2>&1; then
  nix profile add "${PROFILE_ARGS[@]}" "path:$ROOT#umbriel-settings"
else
  nix profile install "${PROFILE_ARGS[@]}" "path:$ROOT#umbriel-settings"
fi

echo
echo "Installed. Run: umbriel-settings"
