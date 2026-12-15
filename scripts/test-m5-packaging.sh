#!/usr/bin/env bash
# SPDX-License-Identifier: LGPL-2.1-or-later
# Real Arch makepkg, without -s/-i, pacman writes, services, buses or hardware.
set -euo pipefail
(($# == 0 && EUID != 0)) || { echo 'Run unprivileged, without arguments' >&2; exit 2; }
[[ -z ${IN_NIX_SHELL:-} ]] || { echo 'Use an ordinary Arch shell, not Nix' >&2; exit 2; }
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
base=$root/target/m5-packaging
stage=$base/arch-stage
for path in "$root/target" "$base" "$stage"; do
    [[ ! -L $path ]] || { echo "Symlink staging root forbidden: $path" >&2; exit 1; }
done
export PATH=/usr/bin:/bin:/usr/bin/core_perl
unset LD_LIBRARY_PATH PKG_CONFIG_PATH PKG_CONFIG_LIBDIR PKG_CONFIG_SYSROOT_DIR
unset CFLAGS CXXFLAGS CPPFLAGS LDFLAGS CARGO_TARGET_DIR
umask 022
rm -rf -- "$stage"
mkdir -p "$stage"/{recipe,packages,downloads,logs,tmp,home,cache,cargo-home,extract}
export HOME=$stage/home TMPDIR=$stage/tmp XDG_CACHE_HOME=$stage/cache CARGO_HOME=$stage/cargo-home
export XDG_DATA_HOME=$stage/data XDG_CONFIG_HOME=$stage/config
export ELANPRESS_REPO_ROOT=$root
export DBUS_SYSTEM_BUS_ADDRESS=unix:path=$stage/no-system-bus
export DBUS_SESSION_BUS_ADDRESS=unix:path=$stage/no-session-bus
exec > >(tee "$stage/verification.log") 2>&1
for tool in makepkg fakeroot bsdtar readelf nm python3 desktop-file-validate; do
    command -v "$tool" >/dev/null || { echo "Missing Arch test dependency: $tool" >&2; exit 1; }
done
[[ -f $root/patches/fprintd-1.94.5-elanpress.patch && -f $root/tools/elanpress-enroll-gui/fprintd_client.c ]]
# Source recipes are copied, never use packaging/arch/{src,pkg,*.pkg.tar.*}.
cp -- "$root/packaging/arch/"{PKGBUILD,staging-build.patch,elanpress-fprintd-import,elanpress-enroll-gui.desktop} "$stage/recipe/"
cat > "$stage/makepkg.conf" <<EOF
source /etc/makepkg.conf
BUILDDIR='$stage/build'
PKGDEST='$stage/packages'
SRCDEST='$stage/downloads'
LOGDEST='$stage/logs'
PKGEXT='.pkg.tar.zst'
PACKAGER='Elanpress isolated staging test <staging@example.invalid>'
EOF
before_lib=$(git -C "$root/work/elanpress" diff --binary HEAD | sha256sum)
before_daemon=$(git -C "$root/work/fprintd-1.94.5" diff --binary HEAD | sha256sum)
cd "$stage/recipe"
makepkg --config "$stage/makepkg.conf" --printsrcinfo > "$stage/SRCINFO"
# No dependency installation, package installation or check() suppression.
makepkg --config "$stage/makepkg.conf" --log
[[ $(git -C "$root/work/elanpress" diff --binary HEAD | sha256sum) == "$before_lib" ]]
[[ $(git -C "$root/work/fprintd-1.94.5" diff --binary HEAD | sha256sum) == "$before_daemon" ]]
shopt -s nullglob
archives=("$stage/packages/"*.pkg.tar.zst)
((${#archives[@]} == 3))
for archive in "${archives[@]}"; do
    name=$(bsdtar -xOf "$archive" .PKGINFO | awk '$1 == "pkgname" {print $3}')
    mkdir "$stage/extract/$name"
    bsdtar -xf "$archive" -C "$stage/extract/$name"
done
python3 - "$stage" "$root" <<'PY'
import os, pathlib, re, subprocess, sys
p, root = map(pathlib.Path, sys.argv[1:])
names = ('libfprint-elanpress-rust', 'fprintd-elanpress', 'elanpress-enroll-gui')
lib, daemon, gui = [p/'extract'/n for n in names]
def metadata(tree):
    result = {}
    for line in (tree/'.PKGINFO').read_text().splitlines():
        if ' = ' in line:
            k, v = line.split(' = ', 1)
            result.setdefault(k, []).append(v)
    return result
lm, dm, gm = map(metadata, (lib, daemon, gui))
for m, name in zip((lm, dm, gm), names):
    assert m['pkgname'] == [name]
    assert m['pkgver'] == ['1.94.10.r2-1']
assert {'libfprint=1.94.100', 'libfprint-2.so=2-64'} <= set(lm['provides'])
assert dm['provides'] == ['fprintd=1.94.5'] and dm['conflict'] == ['fprintd']
assert dm['backup'] == ['etc/fprintd.conf']
assert 'libfprint-elanpress-rust=1.94.10.r2-1' in dm['depend']
assert {'libfprint-elanpress-rust=1.94.10.r2-1', 'fprintd-elanpress=1.94.10.r2-1'} <= set(gm['depend'])
assert 'libfprint-2.so=2-64' in dm['depend']
# Upgrade from r1 transfers all three old GUI/FP3 paths to the GUI package;
# not one non-directory payload may be owned by multiple split packages.
owned = {}
for tree in (lib, daemon, gui):
    for f in tree.rglob('*'):
        if (f.is_file() or f.is_symlink()) and not f.relative_to(tree).as_posix().startswith('.'):
            relative = f.relative_to(tree).as_posix()
            assert relative not in owned, (relative, owned.get(relative), tree.name)
            owned[relative] = tree.name
            assert not (f.lstat().st_mode & 0o6000), f
for name in ('elanpress-enroll-gui', 'elanpress-fp3-validate', 'elanpress-fprintd-import'):
    assert owned['usr/bin/'+name] == gui.name
    assert (gui/'usr/bin'/name).stat().st_mode & 0o777 == 0o755
required = [
    'usr/lib/fprintd', 'usr/lib/security/pam_fprintd.so',
    'usr/lib/systemd/system/fprintd.service',
    'usr/share/dbus-1/system-services/net.reactivated.Fprint.service',
    'usr/share/dbus-1/system.d/net.reactivated.Fprint.conf',
    'usr/share/dbus-1/interfaces/net.reactivated.Fprint.Device.xml',
    'usr/share/dbus-1/interfaces/net.reactivated.Fprint.Manager.xml',
    'usr/share/dbus-1/interfaces/io.github.ybze.Elanpress.Enrollment1.xml',
    'usr/share/polkit-1/actions/net.reactivated.fprint.device.policy',
    'etc/fprintd.conf', 'usr/share/man/man1/fprintd.1.gz',
    'usr/share/man/man8/pam_fprintd.8.gz',
] + ['usr/bin/fprintd-'+x for x in ('enroll', 'verify', 'list', 'delete')]
for path in required:
    assert (daemon/path).is_file(), path
assert not (daemon/'usr/libexec').exists()
assert not (daemon/'etc/pam.d').exists()
assert not (daemon/'etc/polkit-1/rules.d').exists()
assert not (daemon/'var/lib/fprint').exists()  # systemd StateDirectory owns this
unit = (daemon/'usr/lib/systemd/system/fprintd.service').read_text()
assert 'ExecStart=/usr/lib/fprintd' in unit
assert 'StateDirectoryMode=0700' in unit and 'ProtectSystem=strict' in unit
# Exact upstream permission policy and systemd sandbox, not a relaxed variant.
upstream = root/'work/fprintd-1.94.5'
def original(path):
    return subprocess.check_output(['git', '-C', upstream, 'show',
        'b54a007ccf58ac0ae074c7151b223f35cbd17306:'+path], text=True)
assert unit == original('data/fprintd.service.in').replace('@libexecdir@', '/usr/lib')
assert (daemon/'usr/share/dbus-1/system.d/net.reactivated.Fprint.conf').read_text() == original('data/net.reactivated.Fprint.conf')
service = (daemon/'usr/share/dbus-1/system-services/net.reactivated.Fprint.service').read_text()
assert 'Exec=/usr/lib/fprintd' in service and 'User=root' in service
for path in ('etc/fprintd.conf', 'usr/share/polkit-1/actions/net.reactivated.fprint.device.policy'):
    assert (daemon/path).stat().st_mode & 0o777 == 0o644
policy = (daemon/'usr/share/polkit-1/actions/net.reactivated.fprint.device.policy').read_text()
assert '<allow_any>yes</allow_any>' not in policy
assert '<allow_inactive>yes</allow_inactive>' not in policy
import xml.etree.ElementTree as ET
def defaults(xml):
    return {a.attrib['id']: {c.tag: c.text for c in a.find('defaults')} for a in ET.fromstring(xml).findall('action')}
assert defaults(policy) == defaults(original('data/net.reactivated.fprint.device.policy.in'))
assert 'usb:v04F3p0C4D*' in (lib/'usr/lib/udev/hwdb.d/60-autosuspend-libfprint-2.hwdb').read_text()
assert (lib/'usr/lib/pkgconfig/libfprint-2.pc').is_file()
so = lib/'usr/lib/libfprint-2.so.2'
dynamic = subprocess.check_output(['readelf', '-d', so], text=True)
assert re.search(r'\(SONAME\).*\[libfprint-2\.so\.2\]', dynamic)
symbols = subprocess.check_output(['nm', '-D', '--defined-only', so], text=True)
assert not re.search(r'\belanpress_\w+', symbols)
env = dict(os.environ, LD_LIBRARY_PATH=str(lib/'usr/lib'))
for binary in [so, daemon/'usr/lib/fprintd', daemon/'usr/lib/security/pam_fprintd.so',
               *[daemon/'usr/bin'/('fprintd-'+x) for x in ('enroll', 'verify', 'list', 'delete')],
               gui/'usr/bin/elanpress-enroll-gui', gui/'usr/bin/elanpress-fp3-validate']:
    d = subprocess.check_output(['readelf', '-d', binary], text=True)
    assert '(RPATH)' not in d and '(RUNPATH)' not in d, (binary, d)
    linked = subprocess.check_output(['ldd', binary], env=env, text=True)
    assert 'not found' not in linked, (binary, linked)
    if binary.name in ('fprintd', 'elanpress-enroll-gui', 'elanpress-fp3-validate'):
        assert str(lib/'usr/lib/libfprint-2.so.2') in linked, (binary, linked)
        assert 'libfprint-2.so.2' in d
entry = gui/'usr/share/applications/elanpress-enroll-gui.desktop'
subprocess.run(['desktop-file-validate', entry], check=True)
assert 'Exec=elanpress-enroll-gui\n' in entry.read_text()
print('PASS: three real Arch packages, metadata/dependencies, GUI migration ownership, Arch paths, PAM, unchanged sandbox/policy, ELF links and no rpaths')
PY
# The only executed application path is device-free rendering, never enrollment.
unset DISPLAY WAYLAND_DISPLAY
LD_LIBRARY_PATH="$stage/extract/libfprint-elanpress-rust/usr/lib" \
    "$stage/extract/elanpress-enroll-gui/usr/bin/elanpress-enroll-gui" --demo-render "$stage/demo.png"
printf 'PASS: M5 Arch packaging complete; artifacts: %s\n' "$stage"
