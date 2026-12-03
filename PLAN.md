# Umbriel Settings — plan

## Decisions

- Standalone `umbriel-settings` binary using a pinned, vendored copy of Noctalia's `lib/`.
- Managed file: `~/.config/umbriel/umbriel-settings.toml`.
- Integration: add it to `[include.optional].files` in `~/.config/umbriel/config.toml`; optional so deleting the file is safe.
- V1 prioritizes the requested pages: Keybinds, Displays, Icons, Cursors, Default Apps, plus General, Appearance, Input, and Advanced.
- Noctalia's `umbriel` theme template owns Umbriel `[colors]`; the settings app reads them for its own palette but does not edit colors.

## Architecture

```text
src/
  app/       Wayland host, window, page composition, assets, palette
  core/      Umbriel CLI access, managed TOML, schema, rules, XDG/theme helpers
tests/       core, desktop, and schema tests
vendor/      noctalia-ui (verbatim lib/)
assets/      app icon and desktop entry
nix/         Nix package and development shell
```

The Noctalia UI library supplies the renderer, controls, Wayland surfaces, text layout, and input dispatch. A small standalone host owns the event loop, text-input service, assets, palette, and the settings window.

## Persistence

The managed TOML is a sparse override layer:

- Read pages through `umbriel config get <key> --json`.
- Write only edited keys to the managed file.
- Reset removes the managed key, revealing the base value or built-in default.
- TOML includes merge by key and have no delete/tombstone, so a key defined only in the base file cannot be removed from the managed include. Such values are marked “Inherited”; keybind deletion for those entries needs a migration that moves the base `[keybinds]` into the managed file.

Every apply:

1. Serialize to a hidden temp file.
2. Build a validation wrapper in the active config directory that points the optional include at the temp file.
3. Run `umbriel config validate -c <wrapper> --json`.
4. If valid, atomically rename the temp file into place and run `umbriel msg config-reload`.
5. Verify effective values and surface runtime diagnostics.
6. Keep timestamped backups under `$XDG_STATE_HOME/umbriel-settings/backups/`.

Symlinked and read-only config files must be preserved or refused safely; never replace a symlink with a regular file.

## Pages

### V1

| Page | Implementation |
|---|---|
| General | schema-driven |
| Appearance | schema-driven; borders, radius, blur, shadows, title bar, tab bar |
| Animations | schema-driven |
| Input | schema-driven; keyboard, mouse, touchpad |
| Cursors | custom theme/size picker, Xcursor previews |
| Displays | custom output editor |
| Keybinds | custom recorder, action catalog, conflicts |
| Icons | custom theme picker and XDG/Qt/GTK writers |
| Default Apps | custom MIME categories, `mimeapps.list` |
| Layout & Workspaces | schema-driven plus inventory |
| Window Rules | schema-driven plus snapshot detection |
| Hot Corners | four action pickers |
| Autostart | command list |
| Advanced | full schema-generated browser |

### Later

Layer rules, scratchpads, effects, per-device input overrides, visual display arrangement, HDR display fields, mouse/wheel/submap keybinds, localization.

## Milestones

- **M0 (done):** standalone window, renderer, event loop, input/IME, palette, assets, Nix build/install script.
- **M1 (done):** managed TOML store, include editor, validation-before-write, backups, live General page, Apply/Discard/Reset Page.
- **M2 (done):** Keybinds, Displays, and the draggable monitor arrangement viewport.
- **M3 (done):** Icons, Cursors, Default Apps.
- **M4a (done):** Appearance page and runtime schema catalog/value foundation.
- **M4b (done):** Input page with nullable device defaults and scroll-factor modes.
- **M4c (done):** Layout & Workspaces page with global layout/workspaces/overview settings, per-output overrides, a read-only runtime workspace list, and managed workspace rules.
- **M4d (done):** Advanced schema browser with lazy sections, safe scalar editing, and read-only reasons.
- **M4e (done):** Hot Corners and Autostart.
- **M4 complete.**
- **M5a (done):** correctness fixes for saved/staged truth, cursor shadowing, Advanced counts/search, store recovery, navigation, and Apply disclosure.
- **M5b (done):** behavior consistency: Not active/Staged badges, search placeholders/caret, Hot Corners search, and Keybinds bottom actions.
- **M5c (done):** conservative visual consistency: uniform page hero/Live badge and the Displays bottom footer.
- **M5d (done):** exhaustive page dispatch, dead plumbing removal, final docs, and status copy.
- **M5 complete.**
- **M6a (done):** schema-driven Window Rules page with managed/inherited classification, runtime geometry keys, snapshot detection, and validated Apply/Remove actions.
- **Post-M5 polish:** collapsible section cards with jump pills for Appearance, Input, and Layout & Workspaces; collapsible Hot Corners; pill filters for Keybinds and Advanced.

## Safety

- No shell interpolation for helper commands; execute `umbriel` with argv.
- No system or profile installation outside `build-nix.sh`.
- Writes are atomic and validated first.
- Base configuration is never rewritten except for the single optional include line, with confirmation and a backup.
