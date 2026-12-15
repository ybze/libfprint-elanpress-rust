#!/usr/bin/env bash
# SPDX-License-Identifier: LGPL-2.1-or-later
# Isolated live launcher for the real ELAN 04f3:0c4d sensor (M5).
# Builds only under target/m5-nix-live and keeps biometric state in private/.
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
cd "$root"

(( EUID != 0 )) || { echo "Refusing root; run as your ordinary user." >&2; exit 1; }
umask 077
ulimit -c 0

case "${1:-}" in
    --help|-h)
        cat <<'EOF'
Usage: scripts/run-m5-live-nix.sh [GLOBAL-OPTIONS] [COMMAND [ARGS...]]

Isolated M5 live test for the real ELAN 04f3:0c4d sensor. No system install,
no host fprintd control, and no host system-bus connection.

Commands:
  gui [GUI-ARGS...]       Run the real GTK4 enrollment GUI (default command).
                          Example: --finger right-index, --finger right-middle
  list                    Run stock fprintd-list "$USER"
  verify [VERIFY-ARGS...] Run stock fprintd-verify, e.g. -f right-index-finger
  enroll [ENROLL-ARGS...] Run stock fprintd-enroll, e.g. -f right-index-finger
  delete                  Run stock fprintd-delete "$USER"

Global options:
  --build-only            Build and verify library linkage, then exit.
                          Does not inspect USB, start buses, or create private/.
  --rebuild               Force rebuild even if the build cache stamp matches.
  --debug                 Enable libfprint/fprintd debug logs in
                          private/m5-live/daemon.log (0600).
  --deny-enroll           Mock polkit allows verify only (denies enroll).
  -h, --help              Show this help and exit.

Template storage: private/m5-live/state (0700), never /tmp or /var/lib/fprint.
EOF
        exit 0
        ;;
esac

if [[ ${ELANPRESS_M5_SHELL:-} != 1 ]]; then
    exec nix develop --offline .#m5 -c "$root/scripts/run-m5-live-nix.sh" "$@"
fi

exec python3 "$root/scripts/m5-live-nix.py" "$@"
