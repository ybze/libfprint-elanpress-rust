#!/usr/bin/env bash
# Hardware-free M5 daemon integration tests; never install or launch fprintd.
set -euo pipefail
ulimit -c 0
export DBUS_SYSTEM_BUS_ADDRESS=unix:path=/nonexistent/m5-no-system-bus
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
cd "$root"
upstream="$root/work/fprintd-1.94.5"
revision=b54a007ccf58ac0ae074c7151b223f35cbd17306
[[ $(git -C "$upstream" rev-parse v1.94.5^{commit}) == "$revision" ]]
mkdir -p target/m5-server
run=$(mktemp -d "$root/target/m5-server/run.XXXXXX")
mkdir "$run/src"
printf 'Build and test artifacts: %s\n' "$run"
git -C "$upstream" archive "$revision" | tar -x -C "$run/src"
patch --batch --fuzz=0 -d "$run/src" -p1 < patches/fprintd-1.94.5-elanpress.patch
logged() {
    local log=$1
    shift
    if ! "$@" > "$log" 2>&1; then
        tail -n 100 "$log" >&2
        return 1
    fi
}
logged "$run/setup.log" meson setup "$run/build" "$run/src" \
    -Dpam=false -Dman=false -Dsystemd=false -Dgtk_doc=false
logged "$run/build.log" meson compile -C "$run/build"
cflags=(-std=gnu99 -g -O1 -Wall -Wextra -Wno-unused-parameter
    -Werror=implicit-function-declaration '-DG_LOG_DOMAIN="fprintd"'
    '-DLOCALEDIR="/nonexistent"' '-DPLUGINDIR="/nonexistent"'
    -I"$run/src/src" -I"$run/build" -I"$run/build/src")
if [[ ${M5_SANITIZE:-0} == 1 ]]; then
    cflags+=(-fsanitize=address,undefined -fno-omit-frame-pointer)
    # GLib/libfprint process-global caches are outside this test's ownership.
    export ASAN_OPTIONS="detect_leaks=0:abort_on_error=1${ASAN_OPTIONS:+:$ASAN_OPTIONS}"
    export UBSAN_OPTIONS="halt_on_error=1${UBSAN_OPTIONS:+:$UBSAN_OPTIONS}"
fi
# pkg-config deliberately expands compiler/linker argument lists.
# shellcheck disable=SC2046
${CC:-cc} "${cflags[@]}" tests/test-fprintd-extension.c \
    "$run/build/src/fprintd-dbus.c" "$run/build/src/fprintd-enums.c" \
    $(pkg-config --cflags --libs gio-unix-2.0 gmodule-2.0 polkit-gobject-1 libfprint-2) \
    -o "$run/test-fprintd-extension"
logged "$run/test-session.log" "$run/test-fprintd-extension" "$@"

# Exercise the unchanged upstream policy on a second private GTestDBus bus,
# with Arch's default system-bus message rules, NOT the host system bus config.
# Only the test UID's service-name ownership is added (the real daemon is root).
python3 - "$run" <<'PY'
import os, pathlib, sys
from xml.sax.saxutils import escape
run = pathlib.Path(sys.argv[1])
policy = escape(str(run / 'src/data/net.reactivated.Fprint.conf'))
(run / 'policy.conf').write_text('''<busconfig>
  <type>session</type>
  <listen>unix:tmpdir=/tmp</listen>
  <auth>EXTERNAL</auth>
  <policy context="default">
    <allow user="*"/>
    <deny own="*"/>
    <deny send_type="method_call"/>
    <allow send_type="signal"/>
    <allow send_requested_reply="true" send_type="method_return"/>
    <allow send_requested_reply="true" send_type="error"/>
    <allow receive_type="method_call"/>
    <allow receive_type="method_return"/>
    <allow receive_type="error"/>
    <allow receive_type="signal"/>
    <allow send_destination="org.freedesktop.DBus" send_interface="org.freedesktop.DBus"/>
  </policy>
  <include>''' + policy + '''</include>
  <policy user="''' + str(os.getuid()) + '''">
    <allow own="net.reactivated.Fprint"/>
  </policy>
</busconfig>
''')
wrapper = run / 'private-dbus-daemon'
wrapper.write_text('''#!/usr/bin/env python3
import os, sys
args = []
skip = False
for arg in sys.argv[1:]:
    if skip:
        skip = False
    elif arg == '--config-file':
        skip = True
    elif not arg.startswith('--config-file='):
        args.append(arg)
os.execvp('dbus-daemon', ['dbus-daemon', '--config-file=' + os.environ['M5_DBUS_CONFIG']] + args)
''')
wrapper.chmod(0o755)
PY
export G_TEST_DBUS_DAEMON="$run/private-dbus-daemon" M5_DBUS_CONFIG="$run/policy.conf"
logged "$run/test-policy.log" "$run/test-fprintd-extension" "$@"
printf '\nPrivate session bus:\n'
awk '/^ok |^not ok |^1\.\./' "$run/test-session.log"
printf '\nPrivate bus with upstream policy + system-style defaults:\n'
awk '/^ok |^not ok |^1\.\./' "$run/test-policy.log"
printf '\nPASS: daemon and standard CLI built; no installation, USB, host bus, or real prints.\n'
