{
  description = "A Nix Flake for a bare-metal Rust Operating System";

  inputs = {
    nixpkgs.url = "github:nixos/nixpkgs/nixos-unstable";
    rust-overlay.url = "github:oxalica/rust-overlay";
    utils.url = "github:numtide/flake-utils";
    dev-tools.url = "github:sae-os/dev-tools";
  };

  outputs =
    {
      self,
      nixpkgs,
      rust-overlay,
      utils,
      dev-tools,
    }:
    utils.lib.eachDefaultSystem (
      system:
      let
        overlays = [ (import rust-overlay) ];
        pkgs = import nixpkgs { inherit system overlays; };
        toolchain = import ./nix/toolchain.nix { inherit pkgs; };
        deps = import ./nix/dependencies.nix { inherit pkgs toolchain; };
        source = import ./nix/sources.nix { inherit pkgs; };
        packages = import ./nix/packages.nix { inherit pkgs toolchain deps source; };
      in
      {
        packages = packages // pkgs.lib.optionalAttrs (dev-tools.packages ? ${system}) {
          inherit (dev-tools.packages.${system}) mess;
        };
        apps = import ./nix/apps.nix { inherit pkgs packages; };
        checks = import ./nix/checks.nix { inherit pkgs packages toolchain source; };
        devShells = import ./nix/shell.nix {
          inherit pkgs toolchain deps;
          tools = dev-tools.packages.${system} or { };
        };
      }
    );
}
