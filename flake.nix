# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
#
# Development shell with every toolchain the presets and QEMU tests use:  nix develop
# Not yet evaluated: the development cloud session could not fetch nixpkgs (GitHub access
# restricted there). CI uses apt packages; treat this shell as best effort until checked.
{
  description = "Clio: embedded-first C++20 observability";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-24.11";

  outputs = { self, nixpkgs }:
    let
      systems = [ "x86_64-linux" "aarch64-linux" ];
      forAll = f: nixpkgs.lib.genAttrs systems (s: f nixpkgs.legacyPackages.${s});
    in {
      devShells = forAll (pkgs: {
        default = pkgs.mkShell {
          packages = with pkgs; [
            cmake ninja gcc clang llvm gcovr
            gcc-arm-embedded
            pkgsCross.aarch64-multiplatform.buildPackages.gcc
            qemu
            rsyslog
            (python3.withPackages (p: with p; [ pytest hypothesis pyelftools pyserial protobuf ]))
          ];
        };
      });
    };
}
