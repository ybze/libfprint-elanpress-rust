#!/usr/bin/env bash
# Diagnostics: G_MESSAGES_DEBUG=libfprint ./scripts/run-enroll-gui.sh ...
# libfprint uses G_LOG_DOMAIN="libfprint"; keep redirected live logs in private/ (0600).
# Isolated manual launcher. Demo/help paths never inspect USB, not even sysfs.
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
cd "$root"
((EUID != 0)) || { echo "Refusing root; run as your ordinary user." >&2; exit 1; }
umask 077
safe_mode=false
for arg in "$@"; do
    case "$arg" in
        --demo-render|--demo-render=*|--demo-render-retry|--demo-render-retry=*|--demo-render-complete|--demo-render-complete=*|--demo-window|--help|-h) safe_mode=true ;;
    esac
done
if [[ -z ${IN_NIX_SHELL:-} ]]; then
    exec nix develop --offline -c "$root/scripts/run-enroll-gui.sh" "$@"
fi
[[ -x target/gui/elanpress-enroll-gui ]] || {
    echo "Build first: nix develop --offline -c ./scripts/build-gui-isolated.sh" >&2; exit 1;
}
if ! $safe_mode; then
    found=false
    for usb in /sys/bus/usb/devices/*; do
        [[ -r $usb/idVendor && -r $usb/idProduct ]] || continue
        [[ $(< "$usb/idVendor") == 04f3 && $(< "$usb/idProduct") == 0c4d ]] || continue
        found=true
        bus=$(< "$usb/busnum")
        dev=$(< "$usb/devnum")
        printf -v node '/dev/bus/usb/%03d/%03d' "$((10#$bus))" "$((10#$dev))"
        if [[ ! -r $node || ! -w $node ]]; then
            printf 'USB ACL missing. Grant only this device, then retry:\n  sudo setfacl -m u:%s:rw %q\n' "$EUID" "$node" >&2
            exit 1
        fi
        break
    done
    $found || { echo "ELAN 04f3:0c4d not found. Use --demo-render or --demo-window for simulation." >&2; exit 1; }
fi
export FP_DRIVERS_ALLOWLIST=elanpress
export LD_LIBRARY_PATH="$root/work/elanpress/build-rust-nix/libfprint"
exec "$root/target/gui/elanpress-enroll-gui" "$@"
