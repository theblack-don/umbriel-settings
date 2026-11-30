{
  description = "Standalone settings application for the Umbriel Wayland compositor";

  inputs = {
    nixpkgs.url = "https://channels.nixos.org/nixos-unstable/nixexprs.tar.zst";
  };

  outputs =
    { self, nixpkgs }:
    let
      inherit (nixpkgs.lib) genAttrs;

      systems = [
        "x86_64-linux"
        "aarch64-linux"
      ];

      forEachSystem =
        perSystem:
        genAttrs systems (
          system:
          let
            pkgs = nixpkgs.legacyPackages.${system};
          in
          perSystem { inherit pkgs system; }
        );
    in
    {
      packages = forEachSystem (
        { pkgs, ... }:
        rec {
          default = pkgs.callPackage ./nix/package.nix { };
          umbriel-settings = default;
        }
      );

      devShells = forEachSystem (
        { pkgs, ... }:
        {
          default = pkgs.callPackage ./nix/devshell.nix {
            umbriel-settings = self.packages.${pkgs.stdenv.hostPlatform.system}.default;
          };
        }
      );

      apps = forEachSystem (
        { pkgs, ... }:
        {
          default = {
            type = "app";
            program = "${self.packages.${pkgs.stdenv.hostPlatform.system}.default}/bin/umbriel-settings";
          };
        }
      );
    };
}
