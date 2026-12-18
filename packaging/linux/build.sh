#!/usr/bin/env bash
# SPDX-License-Identifier: LGPL-2.1-or-later
# Stage a private daemon + library + GUI. Never write to the system.
set -euo pipefail
if (( EUID == 0 || $# > 1 )) || [[ ${1-} != '' && ${1-} != --check ]]; then
    echo 'Usage (as an ordinary user): packaging/linux/build.sh [--check]' >&2
    exit 2
fi
if [[ -n ${IN_NIX_SHELL:-} && ${1-} != --check ]]; then
    echo 'Use a native distro shell for installation. Nix shells support --check only.' >&2
    exit 2
fi
cd "$(dirname -- "$0")/../.."
repo=$PWD
export LC_ALL=C GIT_NO_REPLACE_OBJECTS=1
unset LD_LIBRARY_PATH LD_PRELOAD
exec 3>&1 1>&2  # stdout is reserved for the verified staging path
for cmd in git cargo rustc meson ninja cc c++ pkg-config patch patchelf gettext msgfmt gdbus-codegen glib-mkenums; do
    command -v "$cmd" >/dev/null || { echo "Missing build tool: $cmd"; exit 1; }
done
if ! rustc --version | awk -F '[ .]' '$2 > 1 || ($2 == 1 && $3 >= 88) { ok=1 } END { exit !ok }'; then
    echo 'Rust 1.88 or later is required. Check rustc --version.'
    exit 1
fi
pkg-config --print-errors --exists 'gtk4 >= 4.12' pangocairo gusb polkit-gobject-1 gio-unix-2.0
umask 022
mkdir -p target
run=$(mktemp -d "$repo/target/linux-build.XXXXXX")
trap 'rm -rf -- "$run"' EXIT

# Use pinned objects, not the contents of a developer's working tree.
archive() {
    local src=$1 url=$2 rev=$3 dest=$4
    if [[ ! -e $src ]]; then
        src=$dest.git
        git init -q --bare "$src"
        git -C "$src" fetch --depth=1 --no-tags "$url" "$rev"
    fi
    mkdir "$dest"
    git -C "$src" archive "$rev" | tar -xC "$dest"
}
archive work/elanpress https://github.com/filip-rs/libfprint.git \
    157f5d68a5a9abe610a0841165fcd814ba4c3b3d "$run/lib-src"
archive work/fprintd-1.94.5 https://gitlab.freedesktop.org/libfprint/fprintd.git \
    b54a007ccf58ac0ae074c7151b223f35cbd17306 "$run/fprintd-src"
cp driver/elanpress/*.[ch] "$run/lib-src/libfprint/drivers/"
patch --batch --fuzz=0 -p1 -d "$run/lib-src" < driver/elanpress/meson-integration.patch
patch --batch -p1 -d "$run/lib-src" < packaging/arch/staging-build.patch
patch --batch --fuzz=0 -p1 -d "$run/fprintd-src" < patches/fprintd-1.94.5-elanpress.patch

ln -s "$repo/crates" "$run/crates"
cargo build -p elanpress-core --target-dir "$run/target" --release --offline --locked
meson setup "$run/lib-build" "$run/lib-src" --buildtype=release \
    -Ddrivers=elanpress -Delanpress_core_root="$run" \
    -Ddoc=false -Dintrospection=false -Dinstalled-tests=false \
    -Dudev_rules=disabled -Dudev_hwdb=disabled
meson compile -C "$run/lib-build" fprint-2
export PKG_CONFIG_PATH="$run/lib-build/meson-uninstalled${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
if [[ $(pkg-config --variable=prefix libfprint-2) != "$run/lib-build" ]]; then
    echo 'pkg-config did not select the local libfprint build.'
    exit 1
fi
meson setup "$run/fprintd-build" "$run/fprintd-src" --buildtype=release \
    --prefix=/usr --sysconfdir=/etc --localstatedir=/var \
    -Dpam=false -Dsystemd=false -Dman=false -Dgtk_doc=false
meson compile -C "$run/fprintd-build" fprintd

out=$run/elanpress
install -Dm755 "$run/lib-build/libfprint/libfprint-2.so.2" "$out/lib/libfprint-2.so.2"
install -Dm755 "$run/fprintd-build/src/fprintd" "$out/libexec/fprintd"
mkdir "$out/bin"
# shellcheck disable=SC2046
cc -std=c11 -Wall -Wextra -Werror -O2 -DELANPRESS_INSTALLED_BUILD=1 \
    -Idriver/elanpress -Icrates/elanpress-core/include \
    tools/elanpress-enroll-gui/{main,gui_render,gui_state,storage_helper,demo,fprintd_client}.c \
    $(pkg-config --cflags --libs gtk4 pangocairo gusb libfprint-2) -lm -o "$out/bin/elanpress-enroll-gui"

# Meson links against the build tree. Retain only the installed private library
# directory (and immutable Nix dependencies for the disposable check).
for file in "$out/lib/libfprint-2.so.2" "$out/libexec/fprintd" "$out/bin/elanpress-enroll-gui"; do
    paths=()
    if [[ $file != "$out/lib/"* ]]; then paths+=('$ORIGIN/../lib'); fi
    if [[ ${1-} == --check ]]; then
        IFS=: read -ra deps <<< "$(patchelf --print-rpath "$file")"
        for dir in "${deps[@]}"; do
            if [[ $dir == /nix/store/* ]]; then paths+=("$dir"); fi
        done
    fi
    if (( ${#paths[@]} )); then
        patchelf --set-rpath "$(IFS=:; echo "${paths[*]}")" "$file"
    else
        patchelf --remove-rpath "$file"
    fi
    links=$(ldd "$file")
    if [[ $links == *'not found'* ]]; then echo "$links"; exit 1; fi
    if [[ $file != "$out/lib/"* ]]; then
        resolved=$(awk '/libfprint-2\.so\.2 => / {sub(/^.* => /, ""); sub(/ \(0x[[:xdigit:]]+\)$/, ""); print}' <<< "$links")
        [[ $resolved -ef $out/lib/libfprint-2.so.2 ]] || { echo "Wrong libfprint: $resolved"; exit 1; }
    fi
done
"$out/bin/elanpress-enroll-gui" --demo-render-complete "$run/demo.png"
test -s "$run/demo.png"
if [[ ${1-} != --check ]]; then
    stage=$(mktemp -d "$repo/target/elanpress.XXXXXX")
    mv "$out" "$stage/elanpress"
    printf '%s\n' "$stage/elanpress" >&3
fi
