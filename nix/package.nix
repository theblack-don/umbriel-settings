{
  lib,
  stdenv,
  meson,
  ninja,
  pkg-config,
  wayland-scanner,
  wayland,
  wayland-protocols,
  libGL,
  libglvnd,
  freetype,
  fontconfig,
  cairo,
  pango,
  harfbuzz,
  libxkbcommon,
  glib,
  libwebp,
  libjxl,
  librsvg,
  stb,
  fetchFromGitHub,
  nlohmann_json,
  tomlplusplus,
  autoAddDriverRunpath,
}:

let
  version = lib.fileContents ../VERSION;
  # Noctalia's UI library needs a recent stb_image_resize2.h. Keep the same
  # revision Noctalia 5.6.0 builds against.
  stb' = stb.overrideAttrs (_: {
    version = "unstable-2025-10-26";
    src = fetchFromGitHub {
      owner = "nothings";
      repo = "stb";
      rev = "f1c79c02822848a9bed4315b12c8c8f3761e1296";
      hash = "sha256-BlyXJtAI7WqXCTT3ylww8zoG0hBxaojJnQDvdQOXJPE=";
    };
  });
in
stdenv.mkDerivation {
  pname = "umbriel-settings";
  inherit version;

  src = lib.cleanSource ../.;

  nativeBuildInputs = [
    meson
    ninja
    pkg-config
    wayland-scanner
    autoAddDriverRunpath
  ];

  buildInputs = [
    wayland
    wayland-protocols
    libGL
    libglvnd
    freetype
    fontconfig
    cairo
    pango
    harfbuzz
    libxkbcommon
    glib
    libwebp
    libjxl
    librsvg
    stb'
    nlohmann_json
    tomlplusplus
  ];

  mesonBuildType = "release";
  mesonFlags = [ "-Dtests=disabled" ];

  meta = with lib; {
    description = "Standalone settings application for the Umbriel Wayland compositor";
    license = licenses.mit;
    platforms = platforms.linux;
    mainProgram = "umbriel-settings";
  };
}
