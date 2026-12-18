# SPDX-License-Identifier: LGPL-2.1-or-later
{ config, lib, options, pkgs, ... }:
let
  packages = import ./packages.nix { inherit pkgs; };
  daemon = packages.fprintd-elanpress;
  separatePam = options.services.fprintd ? enablePam;
in {
  options.services.elanpress.enable = lib.mkEnableOption
    "guided fingerprint enrollment for the ELAN 04f3:0c4d reader";

  config = lib.mkIf config.services.elanpress.enable {
    assertions = [{
      assertion = !config.services.fprintd.tod.enable;
      message = "Elanpress uses its own libfprint driver and cannot be combined with fprintd TOD.";
    }];
    services.fprintd = {
      package = daemon;
    } // lib.optionalAttrs separatePam {
      enable = true;
      enablePam = lib.mkDefault false;
    };
    security.polkit.enable = true;
    services.udev.packages = [ packages.libfprint-elanpress-rust ];

    # On releases such as 26.05, enabling the stock module also enables PAM.
    # Register only the service when the user hasn't enabled it themselves.
    services.dbus.packages = lib.optional (!config.services.fprintd.enable) daemon;
    systemd.packages = lib.optional (!config.services.fprintd.enable) daemon;
    environment.systemPackages = [ packages.elanpress-enroll-gui ]
      ++ lib.optional (!config.services.fprintd.enable) daemon;
  };
}
