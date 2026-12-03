# Umbriel Settings

A standalone settings application for the [Umbriel](https://github.com/noctalia-dev/umbriel) Wayland compositor, built with the same C++ UI framework as Noctalia Settings.

> **Status: M6a complete.** General, Appearance, Input, Layout & Workspaces, Window Rules, Advanced, Hot Corners, Autostart, Keybinds, Displays, Icons, Cursors, and Default Apps are live. M5 polish covers truthful workspace/cursor/autostart states, Advanced counts and search, managed-store recovery, partial-apply disclosure, consistent Noctalia-style heroes, Hot Corners search, Keybinds and Displays bottom actions, and preserved scroll/caret behavior. M6a adds a schema-driven Window Rules page with snapshot-based detection. Icons write GTK/detected Qt/KDE/GSettings, Cursors write Umbriel `[input.cursor]` plus GTK/GSettings, and Default Apps write only `$XDG_CONFIG_HOME/mimeapps.list`.

## What is here

- `src/` — standalone Wayland application and settings UI
- `vendor/noctalia-ui/` — vendored Noctalia `lib/` (MIT), pinned to 5.6.0
- `assets/` — app icon and desktop entry
- `nix/` — Nix package and development shell
- `build-nix.sh` — builds and installs through the user's Nix profile

## Search

- Content-search pages filter their own rows and cards; their search placeholder names the page, such as `Search hot corners…`.
- Other pages use `Search pages…` and filter the sidebar page list.
- Search text and caret position are preserved across rebuilds. IME preedit composition is not preserved.

## Page layout

- Pages use a uniform card hero: a Primary glyph tile, the page title with a Live badge, and the page description.
- Boolean toggles are right-aligned on their row title, and the content column is capped at a Noctalia-style maximum width on wide windows.
- Long settings pages end with an Apply/Discard footer. Displays keeps Reset Displays in its Summary card and does not duplicate it in the footer.
- **Reload** in the header (or Ctrl+R) re-reads `config.toml`, the managed settings file, live outputs and workspaces, and the icon, cursor, and application catalogs. It refuses while the rule editor or unapplied edits are open, so staged changes are not lost.

## Sections and filters

- Appearance, Input, and Layout & Workspaces show a compact jump-pill row directly under the page hero and list every section as a collapsible card. All cards start collapsed; expansion is remembered per page for the session. Clicking a pill expands its card and scrolls it to the top, and clicking a card header toggles it.
- Hot Corners uses the same collapsible cards without jump pills.
- Keybinds uses filter pills for All and each action group. Selecting a pill filters the list and the Showing count follows it.
- Advanced uses category filter pills for All, Animation, Effects & theme, Rules, System, and Other, and keeps its lazy-loading schema cards.
- Status, summary, notices, and Apply/Discard cards are always visible and never collapsible.
- Search hides pills, searches every section, and renders matching rows in flat expanded cards. Clearing search restores the accordion and its expansion state.
- The Layout runtime workspace list stays hidden while searching.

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

Tests run inside the development shell: configure with `meson setup build -Dtests=enabled --reconfigure` and run `meson test -C build --print-errorlogs`. The Nix package intentionally keeps tests disabled.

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

## Appearance page

`umbriel-settings --page appearance` is driven by Umbriel's runtime schema.

- Reads option metadata from `umbriel config schema --json` and effective values from `umbriel config get appearance --json`.
- Curated sections: Window frame, Blur, Shadow, Title bar, and Tab bar.
- Supports booleans, integers, floats, enums, strings, and string arrays. Float sliders stage on drag end; string arrays preserve order and use suggested title-bar buttons.
- Managed values are written sparsely to `umbriel-settings.toml`. Rows show Managed, Pending reset, Not active, Staged, Inherited, Default, or Unset state.
- **Not active** compares the saved managed file with effective values. Shadowed saved values stay Not active while a new edit is staged, and pending managed edits also carry a **Staged** badge.
- Search filters rows and sections by label, path, or description.
- **Reset Page** removes only `appearance.*` leaves from the managed file. Theme-owned `colors.*` values are never edited.
- **Apply** uses the normal validated publish/reload flow and refreshes the effective Appearance snapshot and saved baseline afterward.
- If the schema or effective-value query fails, the page shows the error and keeps controls read-only.

## Input page

`umbriel-settings --page input` is driven by the same runtime schema.

- Curated sections: Keyboard, Pointer & focus, Mouse, Touchpad, Tablet, Touch, Cursor behavior, and Drag edge scroll.
- Nullable device values use an explicit **Device default** choice. Booleans show Device default / Off / On; enums prepend Device default; numbers use Default / Custom with the scalar control only when a value exists.
- Strings submit on Enter or focus loss; empty input returns to the device default. Acceleration profiles accept `flat`, `adaptive`, or a custom curve.
- Float arrays accept comma or space separated numbers and report malformed input without staging it.
- Touchpad scroll factor has a dedicated Default / Uniform / Per-axis control. Per-axis writes a table with `horizontal` and `vertical`.
- Rows show Managed, Pending reset, Not active, Staged, Inherited, Default, or Unset state, and search filters by label, path, or description.
- Cursor theme and size stay on the Cursors page. Per-device `[[input.device]]` rules are reported but remain file-managed.
- **Reset Page** removes `input.*` leaves while keeping `input.cursor.theme`, `input.cursor.size`, and per-device rules.
- **Apply** uses the normal validated publish/reload flow and refreshes the effective Input snapshot and saved baseline afterward.

## Layout & Workspaces page

`umbriel-settings --page layout` covers global layout, workspaces, and overview behavior.

- Curated sections: Layout, Scrolling, Dwindle, Master, Stacking, Tabs, Struts, Workspaces, and Overview.
- Layout mode, gap, extent presets, fullscreen exit behavior, struts, and the rest are read from the runtime schema and written sparsely to `umbriel-settings.toml`.
- `new_exits_fullscreen` is a toggle-chip control. Selecting **All** writes the string `all`; selecting individual values writes an array, with an empty array when nothing is selected.
- Per-output overrides use **Inherit** for layout mode and scrolling extent, plus workspace axis and cyclic workspace settings. Other output keys are left untouched.
- **Runtime workspaces** are read from `umbriel workspaces --json`, grouped by output, and show Active, Focused, and Override state with layout and window counts. The list is read-only.
- **Workspace rules** are managed as `[[workspace]]` entries. Inherited effective rules are shown read-only with an explanation of the file that owns them; duplicate selectors are rejected across effective and managed rules.
- The focused rule editor covers layout mode, gap, struts, scrolling extent, master position and width, dwindle preserve-split, and fullscreen exit behavior. Other fields already present in a managed rule are preserved untouched.
- Workspace inventory is managed on the Displays page.
- Search filters rows and sections by label, path, or description, and rule cards by selector or layout summary.
- **Reset Page** removes `layout.*`, `workspaces.*`, `overview.*`, per-output layout overrides, and managed `[[workspace]]` rules. It keeps workspace inventory, inherited rules, and other output keys.
- **Apply** uses the normal validated publish/reload flow and refreshes the layout/output snapshots, saved baselines, runtime workspace list, and workspace rules afterward.

## Window Rules page

`umbriel-settings --page windowrules` (also `window-rules`) manages `[[window_rule]]` entries.

- Managed rules live in `umbriel-settings.toml` and are ordered. Edits, duplicates, deletes, and moves stay in memory until **Apply**.
- Inherited rules stay in `config.toml` or another include and are read-only here. **Copy to managed** creates an editable managed copy without touching the owning file.
- Managed rules are appended through the optional include. A rule defined later in `config.toml` or another include is evaluated after the managed rules and wins conflicting fields; affected cards show a **Later** badge.
- Detection is a snapshot picker fed by `umbriel windows --json`; there is no compositor-side interactive pick. It hides the settings window and, by default, hidden windows. Refresh re-reads the list.
- Defaults capture an anchored exact `match.app_id` plus the floating pixel size. Title, XDG tag, content type, output, position, dialog, and force-floating are opt-in. Position is stored relative to the output's usable area, and tiled, fullscreen, or maximized windows capture no geometry.
- Fields are discovered from `umbriel config schema --json` at runtime, including whichever floating-size or position keys the installed version exposes. The editor uses the schema leaf path, supports Clear/Inherit on every row, and omits border-color fields.
- A rule with no match selectors warns but is allowed; it affects every window. Rules have no enabled flag or description key, so deleting a managed rule is the only way to disable it.
- Search filters managed and inherited cards by summary or raw rule text. **Remove Managed Rules** stages deletion of all managed `[[window_rule]]` entries for the next Apply.

## Advanced page

`umbriel-settings --page advanced` browses the installed Umbriel schema.

- Sections are collapsible and lazy: effective values load only when a section is expanded, while headers show leaf and managed counts.
- Safe scalar types (bool, int, float, string, enum) are editable and staged through the managed file. Nullable values use Default/Inherit controls.
- Dedicated-page keys are hidden by default. **Show dedicated-page keys** reveals them read-only with an owner reason; **Modified only** limits the page to managed or pending changes.
- Read-only reasons distinguish theme-owned colors, file/restart-managed configuration, preset/file-managed effects, file-managed rule lists, keybind-owned globals, containers, and unsupported types.
- Search covers labels, paths, and descriptions and auto-expands matching sections. It includes dedicated-page keys.
- Individual managed rows can be reset. There is deliberately no page-wide Reset on Advanced.
- **Apply** uses the normal validated publish/reload flow and refreshes the effective value caches and saved baseline afterward.

## Hot Corners page

`umbriel-settings --page hotcorners` configures the four screen corners.

- Each corner has an enabled toggle, a delay in milliseconds, and an action string.
- Actions accept the same Umbriel action syntax as keybinds, including `spawn <command>`.
- Disabled corners do nothing, and an empty action is ignored even when the corner is enabled.
- Rows show Managed, Pending reset, Not active, Staged, Inherited, Default, or Unset state with individual Reset buttons.
- The search field filters corner cards and rows by corner title, label, path, or description.
- **Reset Page** removes managed `hot_corners.*` keys.

## Autostart page

`umbriel-settings --page autostart` edits the startup command list.

- Commands run once when Umbriel starts and are stored as a managed `general.autostart` string array.
- The managed list replaces the inherited list. The first add/remove/reorder creates a managed copy; removing the last command stores an explicit empty list that suppresses the inherited list.
- The list editor supports free-form commands, removal, and drag reordering.
- **Reset Page** removes the managed override and restores the inherited list after Apply.
- Applied changes require the next Umbriel startup or restart.

## Keybinds page

`umbriel-settings --page keybinds` opens the keybind editor.

A bottom Apply/Discard footer mirrors the other long pages; the top filter actions remain available.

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
- Reset an individual output or all display overrides; Reset Displays stays in the Summary card
- A bottom Apply/Discard footer matches the other long pages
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
