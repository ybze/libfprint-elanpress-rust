#!/usr/bin/env bash
# SPDX-License-Identifier: LGPL-2.1-or-later
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p target/m5-client
# Only GIO; no GTK/libfprint or hardware access. The executable starts GTestDBus
# and redirects DBUS_SYSTEM_BUS_ADDRESS before constructing any clients.
# Optional: CC=clang CFLAGS='-O1 -g -fsanitize=address,undefined' bash "$0"
read -r -a cflags <<< "${CFLAGS:--O2 -g}"
read -r -a ldflags <<< "${LDFLAGS:-}"
read -r -a gio_cflags <<< "$(pkg-config --cflags gio-2.0)"
read -r -a gio_libs <<< "$(pkg-config --libs gio-2.0)"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror "${cflags[@]}" \
  "${gio_cflags[@]}" -Itools/elanpress-enroll-gui \
  tools/elanpress-enroll-gui/fprintd_client.c tests/test-fprintd-client.c \
  "${ldflags[@]}" "${gio_libs[@]}" -lm -o target/m5-client/test-fprintd-client
exec target/m5-client/test-fprintd-client "$@"
