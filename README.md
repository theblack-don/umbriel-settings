# Umbriel Settings

A standalone settings application for the [Umbriel](https://github.com/noctalia-dev/umbriel) Wayland compositor, built with the same C++ UI framework as Noctalia Settings.

> **Status: M2 complete.** General, Keybinds, and Displays are live. Managed edits are validated with `umbriel config validate`, written to `umbriel-settings.toml`, and reloaded. Icons, Cursors, and Default Apps are next.

## What is here

- `src/` — standalone Wayland application and settings UI
- `vendor/noctalia-ui/` — vendored Noctalia `lib/` (MIT), pinned to 5.6.0
- `assets/` — app icon and desktop entry
- `nix/` — Nix package and development shell
- `build-nix.sh` — builds and installs through the user's Nix profile

## Build and install with Nix

Nothing is installed into `/usr` or `~/.local`. The script builds with Nix, then installs the result into the user's Nix profile. It also runs `git add -A` first so the local path flake sees new files.

```sh
./build-nix.sh
umbriel-settings
```

To use a separate profile:

```sh
UMBRIEL_SETTINGS_PROFILE="$HOME/.local/state/nix/profiles/umbriel-settings" ./build-nix.sh
```

## Development

```sh
nix develop
meson setup build
meson compile -C build
./build/umbriel-settings
```

`nix develop` sets `UMBRIEL_SETTINGS_ASSETS_DIR` and `UMBRIEL_SETTINGS_LIBRARY_ASSETS_DIR` so the source tree runs without installation.

## Managed configuration contract

The persistence model is intentionally narrow:

- It writes `~/.config/umbriel/umbriel-settings.toml`.
- It adds that file to `[include.optional].files` in `config.toml` as an optional include.
- It does not edit the rest of `config.toml`; the include editor preserves comments and unrelated keys.
- Before writing, it validates a temporary candidate include with `umbriel config validate -c`.
- On success it writes the managed file, adds the include if needed, and runs `umbriel msg config-reload`.
- Backups are stored under `$XDG_STATE_HOME/umbriel-settings/backups/`.
- Removing the include line and the managed file cleanly uninstalls the config contribution.
- Icons, cursors, and default applications will use the standard XDG/GTK/Qt locations, not Umbriel TOML.

## General page

`umbriel-settings --page general` opens the first live page. It manages:

- Modifier key (`Mod`)
- Xwayland and its advanced variants
- Cheatsheet, focus-on-activate, modal-dialog attachment, restored maximize
- NVIDIA synchronization workaround

Edits are staged. **Apply** validates and writes; **Discard** drops pending edits; **Reset Page** stages removal of all managed General keys.

## Keybinds page

`umbriel-settings --page keybinds` opens the keybind editor.

- It reads the effective map from `umbriel config get keybinds --json`, which already merges `config.toml` with every include.
- Bindings are grouped by Umbriel’s action categories and show inherited vs. managed state.
- The main search field filters the binding list while this page is active (`Showing N of total`).
- **Managed only** hides inherited bindings so overrides can be reviewed or cleared.
- New bindings use the recorder plus a free-form Umbriel action (`window-close`, `overview-toggle`, `spawn kitty`, …).
- Managed bindings can be rebound or deleted.
- Inherited actions can be overridden; an inherited chord itself must be removed in the file that owns it because TOML includes cannot delete keys.
- Recording activates a `zwp_keyboard_shortcuts_inhibit_v1` inhibitor so Umbriel does not consume a chord that is already bound.

## Displays page

`umbriel-settings --page displays` lists the outputs reported by `umbriel outputs --json`.

- Enable/disable each output
- Select an advertised mode
- Set scale, transform, position, and VRR policy
- Set the workspace inventory (dynamic or a fixed count) and the minimum dynamic workspace count; named workspace lists stay file-managed
- Advanced: HDR, bit depth, direct scanout, tearing, and focus at startup
- A scaled arrangement viewport with draggable monitor rectangles; positions snap when edges align
- Output sections are written as `[output.<connector>]` overrides
- Reset an individual output or all display overrides
- Refresh re-reads the live output state

Live output-management preview is still later work; dragging updates the managed position values and the normal validated config reload applies them.

## Vendored Noctalia UI

`vendor/noctalia-ui/` is kept byte-identical to Noctalia's `lib/` directory. Refresh it with:

```sh
scripts/sync-noctalia-ui.sh [path-to-noctalia/lib]
```

Noctalia is MIT licensed; see `vendor/noctalia-ui/LICENSE`-equivalent notices in the vendored source and the project `CREDITS.md`.
