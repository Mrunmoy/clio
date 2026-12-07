# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
#
# Development shell with every toolchain the presets and QEMU tests use:  nix develop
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
          hardeningDisable = [ "fortify" ];
          packages = with pkgs; [
            cmake ninja gcc clang clang-tools llvm gcovr
            gcc-arm-embedded
            pkgsCross.aarch64-multiplatform.buildPackages.gcc
            qemu
            rsyslog
            babeltrace2
            (python3.withPackages (p: with p; [ pytest hypothesis pyelftools pyserial protobuf ]))
          ];
          shellHook = ''
            export CC="${pkgs.gcc}/bin/gcc"
            export CXX="${pkgs.gcc}/bin/g++"
            export AR="${pkgs.binutils}/bin/ar"
            export NM="${pkgs.binutils}/bin/nm"
            export SIZE="${pkgs.binutils}/bin/size"
            export OBJCOPY="${pkgs.binutils}/bin/objcopy"
            export OBJDUMP="${pkgs.binutils}/bin/objdump"
          '';
        };
      });
    };
}
