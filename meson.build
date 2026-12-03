project(
  'umbriel-settings',
  ['c', 'cpp'],
  version: files('VERSION'),
  meson_version: '>=1.1',
  default_options: [
    'cpp_std=c++23',
    'cpp_extensions=false',
    'warning_level=2',
    'b_ndebug=if-release',
  ],
)

build_tests = get_option('tests').enabled()

cc = meson.get_compiler('c')
cpp = meson.get_compiler('cpp')

# Noctalia's UI library is carried verbatim under vendor/noctalia-ui. It only
# needs a consumer project to run subdir() and provide the install prefix.
noctalia_ui_build_codecs = true
noctalia_ui_system_wuffs = false
subdir('vendor/noctalia-ui')

nlohmann_dep = dependency('nlohmann_json')
tomlplusplus_dep = dependency('tomlplusplus')
glib_dep = dependency('glib-2.0')
gio_dep = dependency('gio-2.0')

wayland_scanner = find_program('wayland-scanner')
wayland_protocols_dep = dependency('wayland-protocols')
wayland_protocols_dir = wayland_protocols_dep.get_variable('pkgdatadir')
shortcuts_inhibit_xml = wayland_protocols_dir / 'unstable' / 'keyboard-shortcuts-inhibit' / 'keyboard-shortcuts-inhibit-unstable-v1.xml'

shortcuts_inhibit_header = custom_target(
  'keyboard-shortcuts-inhibit-client-header',
  input: shortcuts_inhibit_xml,
  output: 'keyboard-shortcuts-inhibit-unstable-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)

shortcuts_inhibit_source = custom_target(
  'keyboard-shortcuts-inhibit-client-source',
  input: shortcuts_inhibit_xml,
  output: 'keyboard-shortcuts-inhibit-unstable-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
  depends: shortcuts_inhibit_header,
)

app_cpp_args = [
  '-Wno-missing-field-initializers',
  '-DUMBRIEL_SETTINGS_VERSION="' + meson.project_version() + '"',
  '-DUMBRIEL_SETTINGS_INSTALL_PREFIX="' + get_option('prefix') + '"',
  '-DUMBRIEL_SETTINGS_INSTALL_DATADIR="' + get_option('datadir') + '"',
  '-DUMBRIEL_SETTINGS_SOURCE_ASSETS="' + meson.current_source_dir() / 'assets' + '"',
  '-DUMBRIEL_SETTINGS_SOURCE_LIBRARY_ASSETS="' + meson.current_source_dir() / 'vendor/noctalia-ui/assets' + '"',
]

app_sources = files(
  'src/main.cpp',
  'src/app/application.cpp',
  'src/app/assets.cpp',
  'src/app/palette.cpp',
  'src/app/schema_form.cpp',
  'src/app/window.cpp',
  'src/core/apply.cpp',
  'src/core/command.cpp',
  'src/core/cursor_theme.cpp',
  'src/core/cursors.cpp',
  'src/core/default_apps.cpp',
  'src/core/desktop_entry.cpp',
  'src/core/external_edits.cpp',
  'src/core/file_io.cpp',
  'src/core/gsettings.cpp',
  'src/core/icon_theme.cpp',
  'src/core/icons.cpp',
  'src/core/include_manager.cpp',
  'src/core/ini.cpp',
  'src/core/keybinds.cpp',
  'src/core/mime_apps.cpp',
  'src/core/schema.cpp',
  'src/core/schema_meta.cpp',
  'src/core/schema_values.cpp',
  'src/core/settings_store.cpp',
  'src/core/umbriel.cpp',
  'src/core/window_rules.cpp',
  'src/core/workspace_rules.cpp',
  'src/core/workspaces.cpp',
  'src/core/xdg.cpp',
  'src/app/shortcuts_inhibit.cpp',
)
app_sources += [shortcuts_inhibit_header, shortcuts_inhibit_source]

app_deps = [
  noctalia_ui_dep,
  noctalia_ui_codecs_dep,
  nlohmann_dep,
  tomlplusplus_dep,
  glib_dep,
  gio_dep,
]

umbriel_settings = executable(
  'umbriel-settings',
  app_sources,
  dependencies: app_deps,
  include_directories: [include_directories('src'), include_directories('.')],
  cpp_args: app_cpp_args,
  install: true,
)

install_data(
  'assets/umbriel-settings.png',
  install_dir: get_option('datadir') / 'umbriel-settings' / 'assets',
)

# The library needs its glyph font and metadata at runtime. Installing the
# library assets into the application asset root keeps one asset directory for
# both roots, which is also what AssetLocator prefers.
install_subdir(
  'vendor/noctalia-ui/assets',
  install_dir: get_option('datadir') / 'umbriel-settings' / 'assets',
  strip_directory: true,
)

install_data(
  'assets/dev.noctalia.UmbrielSettings.desktop',
  install_dir: get_option('datadir') / 'applications',
)

install_data(
  'assets/umbriel-settings.png',
  install_dir: get_option('datadir') / 'icons' / 'hicolor' / '512x512' / 'apps',
)

if build_tests
  core_test = executable(
    'umbriel-settings-core-test',
    files(
      'tests/core_test.cpp',
      'src/core/apply.cpp',
      'src/core/command.cpp',
      'src/core/file_io.cpp',
      'src/core/include_manager.cpp',
      'src/core/keybinds.cpp',
      'src/core/settings_store.cpp',
    ),
    dependencies: [noctalia_ui_dep, nlohmann_dep, tomlplusplus_dep, glib_dep, gio_dep],
    include_directories: include_directories('src'),
    cpp_args: ['-Wno-missing-field-initializers'],
  )
  test('core', core_test, timeout: 60)

  desktop_test = executable(
    'umbriel-settings-desktop-test',
    files(
      'tests/desktop_test.cpp',
      'src/core/cursor_theme.cpp',
      'src/core/cursors.cpp',
      'src/core/default_apps.cpp',
      'src/core/desktop_entry.cpp',
      'src/core/external_edits.cpp',
      'src/core/file_io.cpp',
      'src/core/gsettings.cpp',
      'src/core/icon_theme.cpp',
      'src/core/icons.cpp',
      'src/core/ini.cpp',
      'src/core/mime_apps.cpp',
      'src/core/settings_store.cpp',
      'src/core/xdg.cpp',
    ),
    dependencies: [noctalia_ui_dep, glib_dep, gio_dep, tomlplusplus_dep],
    include_directories: include_directories('src'),
    cpp_args: ['-Wno-missing-field-initializers'],
  )
  test('desktop', desktop_test, timeout: 60)

  schema_test = executable(
    'umbriel-settings-schema-test',
    files(
      'tests/schema_test.cpp',
      'src/core/apply.cpp',
      'src/core/command.cpp',
      'src/core/file_io.cpp',
      'src/core/include_manager.cpp',
      'src/core/schema.cpp',
      'src/core/schema_meta.cpp',
      'src/core/schema_values.cpp',
      'src/core/settings_store.cpp',
      'src/core/window_rules.cpp',
      'src/core/workspace_rules.cpp',
      'src/core/workspaces.cpp',
    ),
    dependencies: [noctalia_ui_dep, nlohmann_dep, tomlplusplus_dep, glib_dep, gio_dep],
    include_directories: include_directories('src'),
    cpp_args: ['-Wno-missing-field-initializers'],
  )
  test('schema', schema_test, timeout: 60)
endif
