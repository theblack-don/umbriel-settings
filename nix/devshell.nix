{
  pkgs,
  umbriel-settings,
}:
pkgs.mkShell {
  inputsFrom = [ umbriel-settings ];

  nativeBuildInputs = with pkgs; [
    meson
    ninja
    pkg-config
    wayland-scanner
    just
    jq
    gdb
  ];

  shellHook = ''
    export UMBRIEL_SETTINGS_ASSETS_DIR="$PWD/assets"
    export UMBRIEL_SETTINGS_LIBRARY_ASSETS_DIR="$PWD/vendor/noctalia-ui/assets"
    echo " umbriel-settings dev shell | meson setup build && meson compile -C build"
  '';
}
