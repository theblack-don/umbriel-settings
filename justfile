# Development helpers. The supported install path is ./build-nix.sh.
configure:
    meson setup build --buildtype=debug --reconfigure

build:
    meson compile -C build

run: build
    ./build/umbriel-settings

test: build
    meson test -C build --print-errorlogs

install-nix:
    ./build-nix.sh
