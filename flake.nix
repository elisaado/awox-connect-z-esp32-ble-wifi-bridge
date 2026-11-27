{
  description = "Devshell for reverse engineering the Awox Connect-Z APK and building ESP32 firmware";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-25.05";
    flake-utils.url = "github:numtide/flake-utils";
  };

  outputs = { self, nixpkgs, flake-utils }:
    flake-utils.lib.eachDefaultSystem (system:
      let
        pkgs = import nixpkgs {
          inherit system;
          config.permittedInsecurePackages = [
            "python3.12-ecdsa-0.19.1"
          ];
        };
      in
      {
        devShells.default = pkgs.mkShell {
          packages = with pkgs; [
            # APK reverse engineering
            jadx          # dex -> java decompiler
            apktool       # resource + smali decoding
            jadx # includes gui too
            python3       # helper scripts
            python3Packages.capstone
            python3Packages.pyelftools
            unzip

            # ESP32 firmware toolchain
            esptool
            arduino-cli   # sketch build & flash (esp32:esp32 board package)
            curl          # install esp32 board index / test the REST API
            git
          ];

          shellHook = ''
            echo "AwoX Connect-Z RE devshell"
            echo " jadx/apktool available; python3 for scripting"
          '';
        };
      });
}
