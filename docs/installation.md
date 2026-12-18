# NixOS and other Linux distributions

**English** · [简体中文](installation.zh-CN.md) · [Arch Linux installation](../packaging/arch/README.md)

Check the reader with `lsusb -d 04f3:0c4d`. Both methods change the fingerprint service for **all users**. Other reader models will be unavailable through `fprintd`. Keep password login available and finish any fingerprint operations before switching services.

Hardware enrollment has been tested on Arch Linux. The builds below have been checked in isolation, not on physical readers running each distribution.

## NixOS

Add this input to your system's `flake.nix`:

```nix
inputs.elanpress.url = "github:ybze/libfprint-elanpress-rust";
```

Include `elanpress` in the `outputs` arguments and add the module and setting to your host's existing `modules` list. For example:

```nix
outputs = { nixpkgs, elanpress, ... }: {
  nixosConfigurations.laptop = nixpkgs.lib.nixosSystem {
    modules = [
      ./configuration.nix
      elanpress.nixosModules.default
      { services.elanpress.enable = true; }
    ];
  };
};
```

The module builds the driver, service and enrollment app with your system's `pkgs` and enables Polkit. Remove conflicting `services.fprintd.package` overrides and disable TOD. For enrollment alone, set only `services.elanpress.enable`. On NixOS 26.05, setting `services.fprintd.enable = true` separately also enables fingerprint authentication in PAM by default.

From your system configuration directory, replace `laptop` with your host name:

```bash
sudo nixos-rebuild build --flake .#laptop
sudo nixos-rebuild switch --flake .#laptop
```

**Without flakes:** clone this repository into `libfprint-elanpress-rust/` next to `configuration.nix`. Add `./libfprint-elanpress-rust/packaging/nix/module.nix` to `imports`, set `services.elanpress.enable = true;` and run `sudo nixos-rebuild switch`.

Continue to [enrollment and verification](../README.md#enroll--verify). **To roll back**, remove the module and setting, restore your previous configuration and rebuild, or boot the previous generation. Rolling back does not delete saved prints.

## Other Linux distributions

This method requires systemd, Polkit and the distribution's `fprintd` package. A [systemd drop-in](../packaging/linux/elanpress.conf) selects the daemon while keeping the distribution's CLI tools, authorization policy and system libraries. You are responsible for updating the files in `/opt/elanpress`.

### Dependencies

Debian 13, Ubuntu 24.04 and newer:

```bash
sudo apt install --no-install-recommends fprintd polkitd git build-essential meson ninja-build pkg-config patch patchelf gettext python3 libglib2.0-dev libgusb-dev libgtk-4-dev libpolkit-gobject-1-dev
```

Fedora:

```bash
sudo dnf install fprintd polkit git gcc gcc-c++ meson ninja-build pkgconf-pkg-config patch patchelf gettext python3 glib2-devel libgusb-devel gtk4-devel polkit-devel
```

You also need **Rust 1.88 or later** and matching Cargo. If your distribution ships an older version, install stable Rust with [rustup](https://rustup.rs/). Check your toolchain and service:

```bash
rustc --version
cargo --version
pkg-config --modversion gtk4
systemctl cat fprintd.service
```

GTK 4.12 or newer is required. Check that the unit specifies `BusName=net.reactivated.Fprint` and the D-Bus activation file (usually `/usr/share/dbus-1/system-services/net.reactivated.Fprint.service`) contains `SystemdService=fprintd.service`. Stop here if your system uses a different service, already overrides its launch command, or blocks execution from `/opt`. Do not disable SELinux or AppArmor.

### Build and install

Run as an ordinary user in a native distribution shell. The script fetches pinned sources, builds the binaries, checks library resolution and renders a synthetic preview.

```bash
git clone https://github.com/ybze/libfprint-elanpress-rust.git
cd libfprint-elanpress-rust
stage=$(./packaging/linux/build.sh) && printf '%s\n' "$stage"
```

After a successful build, stay in the same shell. These commands are for a first installation. Check for existing files before proceeding and do not overwrite another installation.

```bash
(
  set -eu
  test -x "${stage:?}/libexec/fprintd"
  test ! -e /etc/systemd/system/fprintd.service.d/elanpress.conf
  sudo mkdir -p /opt /usr/local/bin
  sudo mkdir -m755 /opt/elanpress
  sudo install -Dm755 "$stage/lib/libfprint-2.so.2" /opt/elanpress/lib/libfprint-2.so.2
  sudo install -Dm755 "$stage/libexec/fprintd" /opt/elanpress/libexec/fprintd
  sudo install -Dm755 "$stage/bin/elanpress-enroll-gui" /opt/elanpress/bin/elanpress-enroll-gui
  sudo ln -s /opt/elanpress/bin/elanpress-enroll-gui /usr/local/bin/elanpress-enroll-gui
  sudo install -Dm644 packaging/linux/elanpress.conf /etc/systemd/system/fprintd.service.d/elanpress.conf
  sudo systemctl daemon-reload
  sudo systemctl try-restart fprintd.service
)
```

Check that `systemctl show -p ExecStart fprintd.service` lists `/opt/elanpress/libexec/fprintd`, then [enroll and verify](../README.md#enroll--verify) as your usual user. If activation fails, see `journalctl -u fprintd.service -b` and restore the distribution service below.

### Rollback and updates

Close the app and finish any verification in progress. Remove only the files installed above, leaving `/var/lib/fprint` intact. To update, build the new version first, then roll back and install it.

```bash
sudo rm /etc/systemd/system/fprintd.service.d/elanpress.conf
sudo systemctl daemon-reload
sudo systemctl try-restart fprintd.service
sudo rm /usr/local/bin/elanpress-enroll-gui
sudo rm /opt/elanpress/{bin/elanpress-enroll-gui,libexec/fprintd,lib/libfprint-2.so.2}
sudo rmdir /opt/elanpress/{bin,libexec,lib} /opt/elanpress
```
