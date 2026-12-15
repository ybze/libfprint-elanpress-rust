{
  description = "Isolated development shell for ELAN 04f3:0c4d press fingerprint engine";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";
  };

  outputs = { self, nixpkgs }:
    let
      systems = [ "x86_64-linux" "aarch64-linux" ];
      forAllSystems = f: nixpkgs.lib.genAttrs systems (system: f nixpkgs.legacyPackages.${system});
    in
    {
      devShells = forAllSystems (pkgs: rec {
        m5 = pkgs.mkShell {
          inputsFrom = [ default ];
          ELANPRESS_M5_SHELL = "1";
          packages = with pkgs; [
            dbus polkit gettext gitMinimal
            (python3.withPackages (ps: [ ps.python-dbusmock ps.pygobject3 ]))
          ];
        };
        default = pkgs.mkShell {
          packages = with pkgs; [
            # C / libfprint build toolchain
            gcc
            meson
            ninja
            pkg-config
            glib
            gusb
            libusb1
            cairo
            gtk4
            pango
            gsettings-desktop-schemas
            usbutils

            # Rust core engine & C FFI toolchain
            rustc
            cargo
            clippy
            rustfmt
            rust-cbindgen

            # Offline evaluation & test scripting
            (python3.withPackages (ps: [ ps.numpy ]))
          ];

          shellHook = ''
            export RUST_BACKTRACE=1
          '';
        };
      });
    };
}
