#!/usr/bin/env bash
# SPDX-License-Identifier: LGPL-2.1-or-later
# Exact PKGBUILD functions, synthetic data, no makepkg/pacman/service/device calls.
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
if [[ -z ${IN_NIX_SHELL:-} ]]; then
    exec nix --option warn-dirty false develop --offline -c "$root/scripts/test-m4-packaging.sh" "$@"
fi
(($# == 0 && EUID != 0)) || { echo 'Run unprivileged, without arguments' >&2; exit 2; }
cd "$root"
umask 077
stage=$root/target/m5-packaging/m4-stage
[[ ! -L $root/target && ! -L $root/target/m5-packaging && ! -L $stage ]] || { echo 'Symlink staging root forbidden' >&2; exit 1; }
rm -rf -- "$stage"
mkdir -p -- "$stage"
# All process-owned caches, logs and temporary files stay under this stage.
export TMPDIR=$stage/tmp HOME=$stage/home XDG_CACHE_HOME=$stage/cache XDG_DATA_HOME=$stage/data
export CARGO_HOME=$stage/cargo-home
mkdir -p "$TMPDIR" "$HOME" "$XDG_CACHE_HOME" "$CARGO_HOME"
export XDG_CONFIG_HOME=$stage/config
export DBUS_SYSTEM_BUS_ADDRESS=unix:path=$stage/no-system-bus
export DBUS_SESSION_BUS_ADDRESS=unix:path=$stage/no-session-bus
exec > >(tee "$stage/verification.log") 2>&1
bash -n packaging/arch/PKGBUILD
bash -n packaging/arch/elanpress-fprintd-import
before=$(git -C work/elanpress diff --binary HEAD | sha256sum)
[[ $(git -C work/elanpress rev-parse HEAD) == 157f5d68a5a9abe610a0841165fcd814ba4c3b3d ]]
export ELANPRESS_REPO_ROOT=$root
# No duplication: staging executes the production build/check/package functions.
source "$root/packaging/arch/PKGBUILD"
srcdir=$stage/src
pkgdir=$stage/pkgdir
rm -rf -- "$srcdir" "$pkgdir" "$stage/fprint-state" "$stage/run" "$stage/data"
mkdir -p "$srcdir" "$pkgdir" "$stage/run" "$XDG_DATA_HOME"
(_build_libfprint; _build_gui; check
 pkgname=libfprint-elanpress-rust; package_libfprint-elanpress-rust
 pkgname=elanpress-enroll-gui; package_elanpress-enroll-gui) 2>&1 | tee "$stage/build.log"
python3 - "$stage/build.log" <<'PY'
import pathlib, sys
log = pathlib.Path(sys.argv[1]).read_text()
assert 'warning:' not in log.lower(), 'Unexpected build warning (see build.log)'
print('PASS: zero build/configuration warnings')
PY
[[ $(git -C "$root/work/elanpress" diff --binary HEAD | sha256sum) == "$before" ]]
lib=$pkgdir/usr/lib/libfprint-2.so.2
[[ -f $lib && -f $pkgdir/usr/lib/pkgconfig/libfprint-2.pc ]]
readelf -d "$lib" > "$stage/lib-dynamic.txt"
readelf -h "$lib" > "$stage/lib-header.txt"
nm -D --defined-only "$lib" > "$stage/lib-symbols.txt"
python3 - "$stage" <<'PY'
import pathlib, re, sys
p = pathlib.Path(sys.argv[1])
assert re.search(r'\(SONAME\).*\[libfprint-2\.so\.2\]', (p/'lib-dynamic.txt').read_text())
assert 'ELF64' in (p/'lib-header.txt').read_text()
assert not re.search(r'\belanpress_\w+', (p/'lib-symbols.txt').read_text())
hwdb = p/'pkgdir/usr/lib/udev/hwdb.d/60-autosuspend-libfprint-2.hwdb'
assert 'usb:v04F3p0C4D*' in hwdb.read_text()
print('PASS: SONAME libfprint-2.so.2, ELF64 => libfprint-2.so=2-64; zero Rust exports; pkgconfig and hwdb')
PY
for binary in elanpress-enroll-gui elanpress-fp3-validate; do
    readelf -d "$pkgdir/usr/bin/$binary" > "$stage/$binary-dynamic.txt"
    python3 - "$stage/$binary-dynamic.txt" <<'PY'
import pathlib, re, sys
dynamic = pathlib.Path(sys.argv[1]).read_text()
assert any('(NEEDED)' in line and '[libfprint-2.so.2]' in line for line in dynamic.splitlines())
for line in dynamic.splitlines():
    if '(RPATH)' in line or '(RUNPATH)' in line:
        assert not re.search(r'/home/|target/|work/', line), line
print('PASS: no build-directory GUI/validator RPATH or RUNPATH')
PY
done
export LD_LIBRARY_PATH=$pkgdir/usr/lib
export PATH=$pkgdir/usr/bin:$PATH
unset DISPLAY WAYLAND_DISPLAY
ldd "$pkgdir/usr/bin/elanpress-enroll-gui" > "$stage/gui-ldd.txt"
resolved=$(awk '/libfprint-2.so/ {print $3}' "$stage/gui-ldd.txt")
[[ $(readlink -f -- "$resolved") == $(readlink -f -- "$lib") ]]
elanpress-enroll-gui --demo-render "$stage/demo.png"
python3 - "$stage/demo.png" <<'PY'
import pathlib, struct, sys, zlib
b = pathlib.Path(sys.argv[1]).read_bytes()
assert b[:8] == b'\x89PNG\r\n\x1a\n' and struct.unpack('>II', b[16:24]) == (520, 504)
o = 8
while o < len(b):
    n, = struct.unpack('>I', b[o:o+4])
    assert zlib.crc32(b[o+4:o+8+n]) & 0xffffffff == struct.unpack('>I', b[o+8+n:o+12+n])[0]
    o += 12+n
assert o == len(b)
print('PASS: headless 520x504 PNG (all chunk CRCs valid)')
PY
# Fixture alone uses private headers. The installed GUI/validator use upstream
# public serialization APIs; none of these constructs FpContext or devices.
read -r -a flags <<< "$(pkg-config --cflags --libs glib-2.0 gio-2.0 gusb)"
cc -std=c11 -Wall -Wextra -Werror -DELANPRESS_INSTALLED_BUILD=1 \
    -I"$root/tools/elanpress-enroll-gui" -I"$srcdir/libfprint-src/libfprint" \
    -I"$srcdir/build/libfprint" -I"$srcdir/libfprint-src/libfprint/nbis/include" \
    -I"$srcdir/libfprint-src/libfprint/nbis/libfprint-include" \
    "$root/tests/m4-fp3-fixture.c" "$root/tools/elanpress-enroll-gui/storage_helper.c" \
    -L"$pkgdir/usr/lib" -lfprint-2 "${flags[@]}" -o "$stage/fixture"
cd "$stage/run" # deliberately outside repo; no private/ directory
storage=$XDG_DATA_HOME/elanpress-enroll-gui/prints.variant
"$stage/fixture" "$storage"
[[ $(stat -c %a "$XDG_DATA_HOME/elanpress-enroll-gui") == 700 && $(stat -c %a "$storage") == 600 ]]
reject() {
    if "$@" > "$stage/rejection.log" 2>&1; then
        printf 'ERROR: unexpectedly accepted: %s\n' "$*" >&2; exit 1
    fi
}
for entry in right-middle:8 right-little:a; do
    finger=${entry%:*}; hex=${entry#*:}
    fp3=$XDG_DATA_HOME/elanpress-enroll-gui/$hex.fp3
    # Omit --storage: exercises installed-mode default, not just an override.
    summary=$(elanpress-enroll-gui --finger "$finger" --export-fp3 "$fp3")
    [[ $summary == "driver=elanpress device_id=0 finger_hex=$hex username=synthetic bytes="*" path=$fp3" ]]
    elanpress-fprintd-import --user synthetic --finger "$finger" --fp3 "$fp3" --state-dir "$stage/dry-state" --dry-run
    [[ ! -e $stage/dry-state ]]
    elanpress-fprintd-import --user synthetic --finger "$finger" --fp3 "$fp3" --state-dir "$stage/fprint-state"
    dest=$stage/fprint-state/synthetic/elanpress/0/$hex
    cmp -- "$fp3" "$dest"
    [[ $(head -c 3 "$dest") == FP3 && $(stat -c %a "$dest") == 600 ]]
    for dir in "$stage/fprint-state" "$stage/fprint-state/synthetic" "$stage/fprint-state/synthetic/elanpress" "$stage/fprint-state/synthetic/elanpress/0"; do
        [[ $(stat -c %a "$dir") == 700 && $(stat -c %u "$dir") == "$EUID" ]]
    done
    elanpress-fp3-validate "$dest" "$hex" # deserialize + byte-exact reserialize
    elanpress-enroll-gui --validate-fp3 "$dest" --finger "$finger"
done
# Verify GLib's HOME fallback in a fresh process (no cached XDG value).
home_storage=$HOME/.local/share/elanpress-enroll-gui/prints.variant
env -u XDG_DATA_HOME "$stage/fixture" "$home_storage"
env -u XDG_DATA_HOME elanpress-enroll-gui --export-fp3 "$HOME/.local/share/elanpress-enroll-gui/fallback.fp3" > "$stage/home-fallback.txt"
elanpress-fp3-validate "$HOME/.local/share/elanpress-enroll-gui/fallback.fp3" 8

import=(elanpress-fprintd-import --user synthetic --finger right-middle --fp3 "$XDG_DATA_HOME/elanpress-enroll-gui/8.fp3")
reject "${import[@]}" --state-dir "$stage/fprint-state/../escape"
reject elanpress-fprintd-import --user ../bad --finger right-middle --fp3 "$fp3" --state-dir "$stage/fprint-state"
reject elanpress-fprintd-import --user synthetic --finger invalid --fp3 "$fp3" --state-dir "$stage/fprint-state"
# Wrong finger (valid FP3), corrupt payload with magic, missing magic, tiny/oversize.
reject elanpress-fprintd-import --user synthetic --finger right-middle --fp3 "$fp3" --state-dir "$stage/fprint-state"
python3 - "$stage" <<'PY'
import pathlib, sys
p = pathlib.Path(sys.argv[1])
(p/'bad-magic').write_bytes(b'BAD'+bytes(125))
(p/'bad-payload').write_bytes(b'FP3'+bytes(125))
(p/'tiny').write_bytes(b'FP3')
with (p/'oversize').open('wb') as f:
    f.write(b'FP3'); f.truncate(4194305)
PY
for bad in bad-magic bad-payload tiny oversize; do
    reject elanpress-fprintd-import --user synthetic --finger right-middle --fp3 "$stage/$bad" --state-dir "$stage/fprint-state"
done
ln -s "$XDG_DATA_HOME/elanpress-enroll-gui/8.fp3" "$stage/input-link"
reject elanpress-fprintd-import --user synthetic --finger right-middle --fp3 "$stage/input-link" --state-dir "$stage/fprint-state"
rm "$stage/input-link"
ln -s "$stage/fprint-state" "$stage/state-link"
reject "${import[@]}" --state-dir "$stage/state-link"
rm "$stage/state-link"
ln -s "$stage/fprint-state/synthetic" "$stage/fprint-state/linkuser"
reject elanpress-fprintd-import --user linkuser --finger right-middle --fp3 "$XDG_DATA_HOME/elanpress-enroll-gui/8.fp3" --state-dir "$stage/fprint-state"
rm "$stage/fprint-state/linkuser"
destination=$stage/fprint-state/synthetic/elanpress/0/8
mv "$destination" "$stage/saved-8"
ln -s "$XDG_DATA_HOME/elanpress-enroll-gui/8.fp3" "$destination"
reject "${import[@]}" --state-dir "$stage/fprint-state"
rm "$destination"
mv "$stage/saved-8" "$destination"
ln "$XDG_DATA_HOME/elanpress-enroll-gui/8.fp3" "$stage/hardlink"
reject "${import[@]}" --state-dir "$stage/fprint-state"
rm "$stage/hardlink"
ln -s "$storage" "$XDG_DATA_HOME/elanpress-enroll-gui/storage-link"
reject elanpress-enroll-gui --storage "$XDG_DATA_HOME/elanpress-enroll-gui/storage-link" --export-fp3 "$XDG_DATA_HOME/elanpress-enroll-gui/refused.fp3"
rm "$XDG_DATA_HOME/elanpress-enroll-gui/storage-link"
chmod 0644 "$storage"
reject elanpress-enroll-gui --export-fp3 "$XDG_DATA_HOME/elanpress-enroll-gui/refused.fp3"
chmod 0600 "$storage"
cmp -- "$XDG_DATA_HOME/elanpress-enroll-gui/8.fp3" "$destination"

ln -s "$storage" "$XDG_DATA_HOME/elanpress-enroll-gui/output-link"
reject elanpress-enroll-gui --export-fp3 "$XDG_DATA_HOME/elanpress-enroll-gui/output-link"
rm "$XDG_DATA_HOME/elanpress-enroll-gui/output-link"
reject elanpress-enroll-gui --finger left-thumb --export-fp3 "$XDG_DATA_HOME/elanpress-enroll-gui/missing.fp3"
reject elanpress-enroll-gui --export-fp3 "$XDG_DATA_HOME/elanpress-enroll-gui/../escape.fp3"
# Installed build must fall back to private/-only as soon as private/ exists.
mkdir private
reject elanpress-enroll-gui --export-fp3 "$XDG_DATA_HOME/elanpress-enroll-gui/refused.fp3"
rm -rf -- "$stage/run/private"
printf 'PASS: installed XDG storage, FP3 8/a export/import byte-exact round trips, 0700/0600, dry-run and negative guards\n'
printf 'PASS: M4 offline staging complete; artifacts: %s\n' "$stage"
