#!/usr/bin/env bash
# Local builds and synthetic tests only. No display, enumeration or install.
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
cd "$root"
if [[ -z ${IN_NIX_SHELL:-} ]]; then
    exec nix develop --offline -c "$root/scripts/build-gui-isolated.sh" "$@"
fi
(($# == 0)) || { echo "Usage: $0 (no arguments)" >&2; exit 2; }
umask 077
libdir=$root/work/elanpress/build-rust-nix/libfprint
src=$root/work/elanpress
[[ -f $libdir/libfprint-2.so ]] || ./scripts/build-libfprint-isolated.sh
[[ -f $libdir/libfprint-2.so ]] || { echo "Missing isolated M3-2 libfprint; build it first" >&2; exit 1; }
# The test generates a genuine synthetic EPTPL001; no crates.io dependencies.
[[ -f target/release/libelanpress_core.a ]] || cargo build -p elanpress-core --release --offline
mkdir -p target/gui
common=(-std=c11 -Wall -Wextra -Werror -g
        -I"$root/tools/elanpress-enroll-gui" -I"$src/libfprint" -I"$libdir"
        -I"$root/driver/elanpress" -I"$root/crates/elanpress-core/include"
        -I"$src/libfprint/nbis/include" -I"$src/libfprint/nbis/libfprint-include")
# shellcheck disable=SC2207
ui_flags=($(pkg-config --cflags --libs gtk4 cairo pangocairo glib-2.0 gio-2.0 gusb))
# shellcheck disable=SC2207
logic_flags=($(pkg-config --cflags --libs glib-2.0 gio-2.0 gobject-2.0 gusb))
logic=(tools/elanpress-enroll-gui/gui_state.c tools/elanpress-enroll-gui/storage_helper.c
       tools/elanpress-enroll-gui/demo.c)
link=("$libdir/libfprint-2.so" "-Wl,-rpath,$libdir")
gcc "${common[@]}" tools/elanpress-enroll-gui/main.c tools/elanpress-enroll-gui/gui_render.c \
    "${logic[@]}" "${link[@]}" "${ui_flags[@]}" -lm -o target/gui/elanpress-enroll-gui
test_flags=(-I"$root/driver/elanpress" -I"$root/crates/elanpress-core/include" -Wl,--wrap=geteuid)
for mode in plain sanitized; do
    sanitizer=()
    [[ $mode == plain ]] || sanitizer=(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-pie -no-pie)
    gcc "${common[@]}" "${test_flags[@]}" "${sanitizer[@]}" tests/test-gui-state.c \
        "${logic[@]}" "${link[@]}" target/release/libelanpress_core.a \
        "${logic_flags[@]}" -lm -lpthread -ldl -o "target/gui/test-gui-state-$mode"
    FP_DRIVERS_ALLOWLIST=elanpress G_DEBUG=fatal-warnings \
        ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
        "target/gui/test-gui-state-$mode"
done
# Explicitly run without either display variable; output is SYNTHETIC ONLY.
env -u DISPLAY -u WAYLAND_DISPLAY target/gui/elanpress-enroll-gui --demo-render target/gui/demo-preview.png
env -u DISPLAY -u WAYLAND_DISPLAY target/gui/elanpress-enroll-gui --demo-render-outer target/gui/demo-outer-preview.png
env -u DISPLAY -u WAYLAND_DISPLAY target/gui/elanpress-enroll-gui --demo-render-retry target/gui/demo-retry-preview.png
env -u DISPLAY -u WAYLAND_DISPLAY target/gui/elanpress-enroll-gui --demo-render-complete target/gui/demo-complete-preview.png
python3 - <<'PY'
from pathlib import Path
import struct
# Alpha-composited ridge contrast, including the brightest possible density glow.
def luminance(rgb):
    c = [v / 255 for v in rgb]
    c = [v / 12.92 if v <= .04045 else ((v + .055) / 1.055) ** 2.4 for v in c]
    return sum(a * b for a, b in zip(c, (.2126, .7152, .0722)))
# heatmap is alpha <=195/255, then multiplied by .10; RGB max=(105,240,251).
for bg in ((13, 21, 36), tuple(a * (1 - .10 * 195 / 255) + b * .10 * 195 / 255
                              for a, b in zip((13, 21, 36), (105, 240, 251)))):
    ridge = tuple(.95 * a + .05 * b for a, b in zip((128, 148, 176), bg))
    contrast = (luminance(ridge) + .05) / (luminance(bg) + .05)
    assert contrast >= 4.5, contrast
    print(f'PASS: unscanned ridge contrast {contrast:.2f}:1')
for p in (Path('target/gui/demo-preview.png'), Path('target/gui/demo-outer-preview.png'), Path('target/gui/demo-retry-preview.png'), Path('target/gui/demo-complete-preview.png')):
    b = p.read_bytes()
    assert len(b) > 1024 and b[:8] == b'\x89PNG\r\n\x1a\n'
    assert struct.unpack('>II', b[16:24]) == (640, 520)
    print(f'PASS: headless synthetic PNG {p} ({len(b)} bytes, 640x520)')
PY
ldd target/gui/elanpress-enroll-gui > target/gui/ldd.txt
resolved=$(awk '/libfprint-2.so/ {print $3}' target/gui/ldd.txt)
[[ $(readlink -f -- "$resolved") == $(readlink -f -- "$libdir/libfprint-2.so") ]] || {
    echo "ERROR: libfprint is not the isolated M3-2 library: $resolved" >&2; exit 1;
}
echo "PASS: strict GTK4 build, 6 tests plain + ASan/UBSan/leaks, isolated linkage: $resolved"
