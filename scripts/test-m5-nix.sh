#!/usr/bin/env bash
# SPDX-License-Identifier: LGPL-2.1-or-later
# Build an entirely separate virtual libfprint. Never install or reuse its binaries.
set -euo pipefail
cd "$(dirname -- "$0")/.."
(( $# == 0 && EUID != 0 )) || { echo 'Run as an ordinary user, with no arguments.' >&2; exit 2; }
if [[ ${ELANPRESS_M5_SHELL:-} != 1 ]]; then
    exec nix develop .#m5 -c bash scripts/test-m5-nix.sh
fi
umask 077
ulimit -c 0
unset LD_PRELOAD LD_LIBRARY_PATH DISPLAY WAYLAND_DISPLAY G_MESSAGES_DEBUG
export DBUS_SYSTEM_BUS_ADDRESS=unix:path=/nonexistent/m5-no-host-bus
export DBUS_SESSION_BUS_ADDRESS=$DBUS_SYSTEM_BUS_ADDRESS
root=$PWD
mkdir -p target/m5-nix
run=$(mktemp -d "$root/target/m5-nix/run.XXXXXX")
# Never leave a runnable test daemon linked to synthetic hardware on success.
trap 'if (( $? == 0 )); then rm -rf -- "$run"; fi' EXIT
echo "Nix integration build: $run"
lib=$run/lib-src
build=$run/lib-build
service=$run/service-src
mkdir -p "$lib" "$service" "$run/prefix/etc"
git -C work/elanpress archive 157f5d68a5a9abe610a0841165fcd814ba4c3b3d | tar -xC "$lib"
git -C work/fprintd-1.94.5 archive b54a007ccf58ac0ae074c7151b223f35cbd17306 | tar -xC "$service"
patch --batch --fuzz=0 -d "$lib" -p1 < driver/elanpress/meson-integration.patch
patch --batch --fuzz=0 -d "$service" -p1 < patches/fprintd-1.94.5-elanpress.patch
cp "$service/data/fprintd.conf" "$run/prefix/etc/"
drivers=$lib/libfprint/drivers
cp driver/elanpress/*.[ch] "$drivers/"
mv "$drivers/elanpress.c" "$drivers/elanpress-real.c"
cp tests/m5-virtual-elanpress.c "$drivers/elanpress.c"
# Even a virtual-only libfprint normally initializes and enumerates USB. Skip
# that step at compile time in this disposable copy, failing on source drift.
python3 - "$lib/libfprint/fp-context.c" <<'PY'
from pathlib import Path
import sys
p = Path(sys.argv[1])
s = p.read_text()
call = '  priv->usb_ctx = g_usb_context_new (&error);'
if s.count(call) != 1:
    sys.exit('Cannot safely disable libfprint USB discovery')
p.write_text(s.replace(call, '  return; /* M5 virtual bus only */\n' + call))
PY
build_step() {
    if ! "$@" >> "$run/build.log" 2>&1; then tail -80 "$run/build.log" >&2; exit 1; fi
}
build_step cargo build --target-dir "$root/target" -p elanpress-core --release --locked --offline
build_step meson setup "$build" "$lib" -Ddrivers=elanpress -Delanpress_core_root="$root" \
    -Ddoc=false -Dintrospection=false -Dinstalled-tests=false -Dudev_rules=disabled -Dudev_hwdb=disabled
build_step meson compile -C "$build" fprint-2
export PKG_CONFIG_PATH="$build/meson-uninstalled:$PKG_CONFIG_PATH"
[[ $(pkg-config --variable=prefix libfprint-2) == "$build" ]]
build_step meson setup "$run/service" "$service" --prefix="$run/prefix" --sysconfdir=etc \
    -Dpam=false -Dsystemd=false -Dgtk_doc=false -Dman=false
build_step meson compile -C "$run/service"
gui=tools/elanpress-enroll-gui
# shellcheck disable=SC2046
build_step cc -std=c11 -Wall -Wextra -Werror -DELANPRESS_INSTALLED_BUILD=1 \
    -I"$gui" -Idriver/elanpress tests/test-m5-gui.c "$gui"/{fprintd_client,gui_state,gui_render,storage_helper,demo}.c \
    $(pkg-config --cflags --libs gtk4 pangocairo gusb libfprint-2) -lm -Wl,-rpath,"$build/libfprint" -o "$run/test-gui"
for exe in "$run/test-gui" "$run/service/src/fprintd"; do
    resolved=$(ldd "$exe" | awk '/libfprint-2.so/ {print $3}')
    [[ $resolved -ef $build/libfprint/libfprint-2.so ]] || { echo "Wrong libfprint for $exe" >&2; exit 1; }
done
python3 tests/test-m5-nix.py "$run"
