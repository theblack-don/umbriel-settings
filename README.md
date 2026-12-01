# Umbriel Settings

A standalone settings application for the [Umbriel](https://github.com/noctalia-dev/umbriel) Wayland compositor, built with the same C++ UI framework as Noctalia Settings.

> **Status: M3 complete.** General, Keybinds, Displays, Icons, Cursors, and Default Apps are live. Managed Umbriel edits are validated with `umbriel config validate`, written to `umbriel-settings.toml`, and reloaded. Icons write GTK/detected Qt/KDE/GSettings, Cursors write Umbriel `[input.cursor]` plus GTK/GSettings, and Default Apps write only `$XDG_CONFIG_HOME/mimeapps.list`. M4 is next.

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
- Icons and default applications use the standard XDG/GTK/Qt locations, not Umbriel TOML. Cursors also write Umbriel's `[input.cursor]` because the compositor owns the live cursor.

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
- Managed bindings can be rebound or deleted; rebinding a **Not active** entry to a free chord makes it effective.
- Inherited bindings are read-only here; change or remove one in the file that owns it.
- A managed override is only active when `config.toml` and later includes do not define the same chord. Shadowed entries show a **Not active** badge with the action Umbriel is actually using.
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

## Icons page

`umbriel-settings --page icons` manages the desktop icon theme across GTK, Qt/KDE, and GSettings.

- Discovers themes from `$XDG_DATA_HOME/icons`, `~/.icons`, and each `$XDG_DATA_DIRS/icons` by reading `index.theme`.
- Shows the effective theme and its source (GSettings, GTK 3, or GTK 4), plus the detected GTK, Qt 5ct/Qt 6ct, and KDE targets.
- Theme rows include a four-icon preview, name, ID, and Current, Hidden, or Missing badges. Hidden themes stay out of the list unless they are current or selected.
- **System default** stages removal of the GTK/Qt/KDE icon keys and a GSettings reset.
- Selecting a theme stages `gtk-icon-theme-name` in `gtk-3.0/settings.ini` and `gtk-4.0/settings.ini`, `icon_theme` in detected Qt configs, `Theme` in `kdeglobals` when present, and the `org.gnome.desktop.interface icon-theme` GSettings key.
- Icon edits are preflighted and backed up; unsafe symlinks and read-only files are refused safely.
- **Apply** validates any pending Umbriel TOML first, writes external icon targets, applies GSettings, and only then publishes TOML. An icons-only Apply does not reload Umbriel.

## Cursors page

`umbriel-settings --page cursors` manages the live cursor theme and size.

- Umbriel's live cursor is owned by `[input.cursor]` in the managed TOML. Changed theme/size keys are written sparsely and reloaded normally.
- GTK3/GTK4 `settings.ini` receive `gtk-cursor-theme-name` and `gtk-cursor-theme-size`; GSettings receives `org.gnome.desktop.interface cursor-theme` and `cursor-size`.
- Themes are discovered from the Xcursor search path by finding directories that contain `cursors/`. Duplicate IDs merge in search order, and `Inherits` drives fallback.
- The list shows four previews (`left_ptr`, `xterm`, `hand2`, `watch`) plus name, exact ID, and Current, Staged, or Missing badges. A larger `left_ptr` preview uses the selected size (capped for layout).
- Size is constrained to 1–512. **Reset Page** stages removal of the managed Umbriel keys, GTK keys, and GSettings values. **Discard** clears pending changes without writing.
- Xcursor previews are decoded internally; no libXcursor dependency is added. Malformed or truncated cursor files are ignored.
- `XCURSOR_PATH` overrides the Xcursor search path. `XCURSOR_THEME` and `XCURSOR_SIZE` are exported by Umbriel only at startup, so already-running Qt/X11/libXcursor applications may keep the old cursor until Umbriel restarts. No environment.d or systemd publication is performed.

## Default Apps page

`umbriel-settings --page defaultapps` manages MIME defaults for common categories.

- Only `$XDG_CONFIG_HOME/mimeapps.list` is written. Lower-precedence mimeapps files remain read-only inputs.
- Desktop-entry discovery reads `$XDG_DATA_HOME/applications` and each `$XDG_DATA_DIRS/applications`, including nested IDs. `NoDisplay` entries are selectable with a badge; `TryExec`, `OnlyShowIn`, and `NotShowIn` are not used to filter candidates.
- Categories cover browsers, mail, files, editors, images, video, audio, PDFs, and archives. Each category shows its current choice, or “Automatic” with the effective fallback.
- Changing a category writes the selected app ID for the category’s primary MIME and any secondary MIME the app declares. **Automatic** removes that category’s MIME keys; **Reset Page** removes every category MIME key from the writable file.
- Lower-precedence and desktop-specific `<desktop>-mimeapps.list` files are never edited. If a desktop-specific file exists, it can override the generic config-home file and the page shows a warning.
- App icons use the effective GTK icon theme and fall back to a generic glyph.
- Apply combines mimeapps edits with icon/cursor edits in one preflighted external write batch. Default-app changes do not publish Umbriel TOML or trigger a config reload by themselves.

## Vendored Noctalia UI

`vendor/noctalia-ui/` is kept byte-identical to Noctalia's `lib/` directory. Refresh it with:

```sh
scripts/sync-noctalia-ui.sh [path-to-noctalia/lib]
```

Noctalia is MIT licensed; see `vendor/noctalia-ui/LICENSE`-equivalent notices in the vendored source and the project `CREDITS.md`.
