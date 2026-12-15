{
  description = "GetShot - a screenshot tool for X11 that stays out of the way";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-26.11";

  outputs =
    { self, nixpkgs }:
    let
      systems = [
        "x86_64-linux"
        "aarch64-linux"
      ];

      forEachSystem = f: nixpkgs.lib.genAttrs systems (system: f nixpkgs.legacyPackages.${system});
    in
    {
      packages = forEachSystem (pkgs: rec {
        getshot = pkgs.callPackage ./nix/package.nix { };
        default = getshot;
      });

      overlays.default = final: _prev: {
        getshot = final.callPackage ./nix/package.nix { };
      };

      apps = forEachSystem (pkgs: rec {
        getshot = {
          type = "app";
          program = "${self.packages.${pkgs.stdenv.hostPlatform.system}.getshot}/bin/getshot";
        };

        default = getshot;
      });

      devShells = forEachSystem (pkgs: {
        default = pkgs.mkShell {
          inputsFrom = [ self.packages.${pkgs.stdenv.hostPlatform.system}.getshot ];
        };
      });
    };
}
