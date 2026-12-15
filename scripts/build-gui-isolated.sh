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
    tools/elanpress-enroll-gui/fprintd_client.c \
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
import zlib

# Decode Cairo's RGB/RGBA PNG rows without adding an imaging dependency.
def pixels(b):
    w, h, depth, mode = struct.unpack('>IIBB', b[16:26])
    assert depth == 8 and mode in (2, 6)
    channels = 3 if mode == 2 else 4
    compressed = bytearray()
    offset = 8
    while offset < len(b):
        n = struct.unpack('>I', b[offset:offset + 4])[0]
        if b[offset + 4:offset + 8] == b'IDAT':
            compressed.extend(b[offset + 8:offset + 8 + n])
        offset += n + 12
    data = zlib.decompress(compressed)
    stride = w * channels
    previous = bytearray(stride)
    result = []
    for y in range(h):
        start = y * (stride + 1)
        kind = data[start]
        row = bytearray(data[start + 1:start + 1 + stride])
        assert kind in range(5)
        for x in range(stride):
            a, c = (row[x - channels], previous[x - channels]) if x >= channels else (0, 0)
            up = previous[x]
            p = a + up - c
            pa, pb, pc = abs(p - a), abs(p - up), abs(p - c)
            predictor = a if pa <= pb and pa <= pc else up if pb <= pc else c
            row[x] = (row[x] + (0, a, up, (a + up) // 2, predictor)[kind]) & 255
        result.extend(tuple(row[x:x + 3]) for x in range(0, stride, channels))
        previous = row
    return result

for suffix, required in (
    ('', ('16A34A', '0067C0', 'CBD5E1', '111827')),
    ('-outer', ('16A34A', '0067C0', 'CBD5E1', '111827')),
    ('-retry', ('16A34A', 'D97706', 'B45309')),
    ('-complete', ('16A34A', '15803D')),
):
    p = Path(f'target/gui/demo{suffix}-preview.png')
    b = p.read_bytes()
    assert len(b) > 1024 and b[:8] == b'\x89PNG\r\n\x1a\n'
    assert struct.unpack('>II', b[16:24]) == (520, 504)
    rgb = pixels(b)
    assert rgb[0] == rgb[519] == rgb[-1] == (249, 250, 251)
    palette = set(rgb)
    for value in required:
        assert tuple(bytes.fromhex(value)) in palette, (p, value)
    print(f'PASS: light-mode palette and headless synthetic PNG {p} ({len(b)} bytes, 520x504)')
PY
ldd target/gui/elanpress-enroll-gui > target/gui/ldd.txt
resolved=$(awk '/libfprint-2.so/ {print $3}' target/gui/ldd.txt)
[[ $(readlink -f -- "$resolved") == $(readlink -f -- "$libdir/libfprint-2.so") ]] || {
    echo "ERROR: libfprint is not the isolated M3-2 library: $resolved" >&2; exit 1;
}
echo "PASS: strict GTK4 build, GUI tests plain + ASan/UBSan/leaks, isolated linkage: $resolved"
