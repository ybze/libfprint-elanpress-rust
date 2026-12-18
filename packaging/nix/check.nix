# SPDX-License-Identifier: LGPL-2.1-or-later
{ pkgs, nixpkgs, module, packages }:
let
  cfg = (nixpkgs.lib.nixosSystem {
    system = pkgs.stdenv.hostPlatform.system;
    modules = [ module { services.elanpress.enable = true; system.stateVersion = "26.05"; } ];
  }).config;
  driver = packages.libfprint-elanpress-rust;
  gui = packages.elanpress-enroll-gui;
  daemon = packages.fprintd-elanpress;
  contains = paths: pkg: builtins.elem (toString pkg) (map toString paths);
in
assert cfg.security.polkit.enable;
assert !(cfg.services.fprintd.enablePam or cfg.services.fprintd.enable);
assert !cfg.security.pam.services.login.fprintAuth;
assert cfg.services.fprintd.package.outPath == daemon.outPath;
assert contains cfg.services.dbus.packages daemon && contains cfg.systemd.packages daemon;
assert contains cfg.services.udev.packages driver && contains cfg.environment.systemPackages gui;
assert contains cfg.environment.systemPackages daemon;
pkgs.runCommand "elanpress-nixos-check" {
  nativeBuildInputs = [ pkgs.patchelf ];
  FONTCONFIG_FILE = pkgs.makeFontsConf { fontDirectories = [ pkgs.dejavu_fonts ]; };
} ''
  set -eu
  grep -Fx 'ExecStart=${daemon}/libexec/fprintd' ${daemon}/lib/systemd/system/fprintd.service
  grep -Fx 'SystemdService=fprintd.service' ${daemon}/share/dbus-1/system-services/net.reactivated.Fprint.service
  test -f ${daemon}/share/dbus-1/system.d/net.reactivated.Fprint.conf
  test -f ${daemon}/share/dbus-1/interfaces/io.github.ybze.Elanpress.Enrollment1.xml
  test -f ${daemon}/share/polkit-1/actions/net.reactivated.fprint.device.policy
  test -f ${daemon}/lib/security/pam_fprintd.so
  test -x ${daemon}/bin/fprintd-verify
  grep -F 'usb:v04F3p0C4D*' ${driver}/lib/udev/hwdb.d/*.hwdb
  test -f ${gui}/share/applications/elanpress-enroll-gui.desktop
  for file in ${daemon}/libexec/fprintd ${gui}/bin/.elanpress-enroll-gui-wrapped; do
    patchelf --print-needed "$file" | grep -Fx libfprint-2.so.2
    patchelf --print-rpath "$file" | tr : '\n' | grep -Fx '${driver}/lib'
  done
  export HOME="$TMPDIR"
  ${gui}/bin/elanpress-enroll-gui --demo-render-complete demo.png
  test -s demo.png
  touch "$out"
''
