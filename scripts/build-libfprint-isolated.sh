#!/usr/bin/env bash
# Only builds and tests local artifacts. Never install or enumerate hardware.
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
cd "$root"
if [[ -z ${IN_NIX_SHELL:-} ]]; then
    exec nix develop --offline -c "$root/scripts/build-libfprint-isolated.sh" "$@"
fi
if (($#)); then
    echo "Usage: $0 (no arguments; remove work/elanpress/build-rust-nix for a clean build)" >&2
    exit 2
fi
src=$root/work/elanpress
build=$src/build-rust-nix
base=157f5d68a5a9abe610a0841165fcd814ba4c3b3d
[[ -d $src/.git || -f $src/.git ]] || { echo "Missing work/elanpress git checkout" >&2; exit 1; }
[[ $(git -C "$src" rev-parse HEAD) == "$base" ]] || { echo "Unexpected libfprint base (expected $base); refusing to stage" >&2; exit 1; }
# Only the explicitly managed staging files may differ. Do not reset other work.
while IFS= read -r path; do
    case "$path" in
        libfprint/drivers/elanpress.c|libfprint/drivers/elanpress.h|libfprint/meson.build|meson_options.txt) ;;
        *) echo "Unrelated libfprint modification: $path; refusing to overwrite" >&2; exit 1 ;;
    esac
done < <(git -C "$src" diff --name-only HEAD)
for path in meson_options.txt libfprint/meson.build; do
    git -C "$src" show "$base:$path" > "$src/$path"
done
git -C "$src" apply --check "$root/driver/elanpress/meson-integration.patch"
git -C "$src" apply "$root/driver/elanpress/meson-integration.patch"
for path in "$root"/driver/elanpress/*.[ch]; do
    cp -- "$path" "$src/libfprint/drivers/"
done
cargo build --workspace --release --offline
options=("-Ddrivers=elanpress" "-Delanpress_core_root=$root"
         -Ddoc=false -Dintrospection=false -Dinstalled-tests=false
         -Dudev_rules=disabled -Dudev_hwdb=disabled)
if [[ -f $build/meson-private/coredata.dat ]]; then
    meson setup --reconfigure "$build" "$src" "${options[@]}"
else
    meson setup "$build" "$src" "${options[@]}"
fi
meson compile -C "$build"
meson test -C "$build" --suite unit-tests --print-errorlogs
# Version script must hide every Rust ABI entry point, including buffer_free.
leaks=$(nm -D --defined-only "$build/libfprint/libfprint-2.so" | awk '$3 ~ /^elanpress_/ {print $3}')
[[ -z $leaks ]] || { printf 'Leaked Rust ABI symbols:\n%s\n' "$leaks" >&2; exit 1; }
for mode in plain sanitized; do
sanitizer=()
[[ $mode == plain ]] || sanitizer=(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-pie -no-pie)
cc -std=c11 -Wall -Wextra -Werror "${sanitizer[@]}" \
   -I"$root/driver/elanpress" -I"$root/crates/elanpress-core/include" \
   -I"$src/libfprint" -I"$build/libfprint" \
   $(pkg-config --cflags glib-2.0 gio-2.0 gobject-2.0 gusb) \
   "$root/tests/test-libfprint-driver.c" \
   -L"$build/libfprint" -Wl,-rpath,"$build/libfprint" -lfprint-2 \
   "$root/target/release/libelanpress_core.a" \
   $(pkg-config --libs glib-2.0 gio-2.0 gobject-2.0 gusb) -lm -lpthread -ldl \
   -o "$build/test-libfprint-driver-$mode"
FP_DRIVERS_ALLOWLIST=elanpress G_DEBUG=fatal-warnings \
    ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
    "$build/test-libfprint-driver-$mode" "$build/libfprint/libfprint-2.so"
# Compile the production adapter into a second test with transport-only mocks.
cc -std=c11 -Wall -Wextra -Werror "${sanitizer[@]}" \
   -I"$root/driver/elanpress" -I"$root/crates/elanpress-core/include" \
   -I"$src/libfprint" -I"$build/libfprint" -I"$src" -I"$build" \
   -I"$src/libfprint/nbis/include" -I"$src/libfprint/nbis/libfprint-include" \
   $(pkg-config --cflags glib-2.0 gio-2.0 gobject-2.0 gusb) \
   "$root/driver/elanpress/test-adapter.c" \
   "$build/libfprint/libfprint-private.a" "$build/libfprint/libnbis.a" \
   -L"$build/libfprint" -Wl,-rpath,"$build/libfprint" -lfprint-2 \
   "$root/target/release/libelanpress_core.a" \
   $(pkg-config --libs glib-2.0 gio-2.0 gobject-2.0 gusb) -lm -lpthread -ldl \
   -o "$build/test-elanpress-adapter-$mode"
G_DEBUG=fatal-warnings ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 \
    UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 "$build/test-elanpress-adapter-$mode"
done
echo "PASS: isolated libfprint build, 3 unit suites, C integration/SSM tests, zero exported Rust ABI symbols"
