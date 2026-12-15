# M4 — Arch integration and recovery

**Runbook only: none of the privileged, USB, service or PAM commands below are
part of automated verification.** Target: this Arch/Hyprland machine, ELAN
`04f3:0c4d`, hyprlock, greetd and polkit. Offline format compatibility is not a
security/accuracy certification. Independent guided live enrollment, impostor
rejection and suspend/resume acceptance remain prerequisites for daily use.

## Pre-flight (manual, before system integration)

- Know your password; verify a usable TTY and keep password authentication intact.
- Complete isolated enrollment/verification and different-finger rejection first.
- Close the lid and resume (or manually run `systemctl suspend`); then from the
  repository run `./scripts/run-enroll-gui.sh --verify --finger right-middle`.
  Regrant the temporary device ACL if the USB node changed. Do not proceed on
  resume failures. These checks access hardware; they were **not** run for M4.
- Offline checks: `./scripts/build-gui-isolated.sh` and
  `./scripts/test-m4-packaging.sh`. See `packaging/arch/README.md` for boundaries.

## 1 — Prerequisites and local package (manual opt-in)

Outside Nix, in the normal Arch shell:

```sh
sudo pacman -S --needed libgusb fprintd
cd packaging/arch
makepkg -si
```

The first command initially installs official libfprint through fprintd.
`makepkg` then builds/tests the local package and asks to replace that library.
Review the transaction. Existing base-devel, Meson/Ninja/Cargo and GTK4 tooling
are used; makepkg installs any missing declared build dependencies.

`libfprint-elanpress-rust` installs `/usr/lib/libfprint-2.so.2`, headers/pkg-config,
autosuspend hwdb, `elanpress-enroll-gui`, the import script and a read-only FP3
validator. It provides **both** `libfprint=1.94.100` and
`libfprint-2.so=2-64`, satisfying fprintd `1.94.5-2`. It conflicts with official
`libfprint`; only elanpress is enabled (other reader drivers are unavailable).
It installs no PAM configuration, fprintd overrides or device-access rules.

## 2 — Guided GUI enrollment → fprintd

Run the installed GUI as your ordinary user, **outside the repository**. Only
this direct non-root USB client needs an ACL. fprintd runs as root through D-Bus
with `DeviceAllow=char-usb_device rw`; fprintd/hyprlock/sudo need **no uaccess rule**.

1. Identify the current `04f3:0c4d` bus/device with `lsusb`. Substitute its exact
   node below; do not grant access to all USB devices. Stop any active fingerprint
   operation first. If fprintd has claimed the reader, stop its service manually.
2. Grant a temporary ACL; enroll with the Windows Hello-style coverage GUI:

```sh
node=/dev/bus/usb/BBB/DDD   # replace with the actual ELAN node, not these letters
sudo setfacl -m "u:$USER:rw" "$node"
cd "$HOME"
elanpress-enroll-gui --finger right-middle
# Finish, use Test Verify, then CLOSE the GUI to release the reader.
sudo setfacl -x "u:$USER" "$node"
```

Installed storage defaults to
`${XDG_DATA_HOME:-$HOME/.local/share}/elanpress-enroll-gui/prints.variant`.
Application directories are 0700; files are owned, single-link regular 0600.
No root, symlinks, dot components or traversal. Outside the repo, installed
absolute storage/export paths are confined to this application directory.
Inside a directory with `private/`, or with a relative `--storage`, the original
repository-private policy applies. The isolated build never enables XDG mode.

Export and import (neither export nor the validator accesses USB/display):

```sh
umask 077
out="${XDG_DATA_HOME:-$HOME/.local/share}/elanpress-enroll-gui/right-middle.fp3"
elanpress-enroll-gui --finger right-middle --export-fp3 "$out"
sudo elanpress-fprintd-import --user "$USER" --finger right-middle --fp3 "$out"
shred -u -- "$out"  # best effort only; SSD/COW/snapshots may retain old blocks
# If shred is unavailable, remove with: rm -f -- "$out"
fprintd-verify --finger right-middle-finger "$USER"
```

The exporter validates libfprint FP3 identity/finger and byte-exact
serialize/deserialize round-trip. The importer validates a private snapshot,
stops an active fprintd before publication, and writes
`/var/lib/fprint/$USER/elanpress/0/8` atomically, root:root 0600 with root:root
0700 directories. Next D-Bus use reactivates fprintd. Right-little is `a`, not
`10`; all mappings are in the packaging README. Reimport replaces that finger
only; metadata username does not override the explicit `--user` destination.
Do not put real dictionaries, exports, screenshots or debug logs into git.
The local GUI dictionary remains after deleting the temporary export.

**Native alternative:** `fprintd-enroll --finger right-middle-finger "$USER"`, then
`fprintd-verify --finger right-middle-finger "$USER"`. This uses stock `fprintd`
without the GUI coverage display, export/import or a USB ACL.

**Optional persistent GUI access (explicit opt-in only):** an administrator may
create `/etc/udev/rules.d/70-elanpress-local.rules` containing only:

```udev
SUBSYSTEM=="usb", ENV{DEVTYPE}=="usb_device", ATTR{idVendor}=="04f3", ATTR{idProduct}=="0c4d", TAG+="uaccess"
```

Then reload rules and reconnect/reboot as appropriate. This grants the active
local session access to this reader; it is **not** installed by the package.
Prefer temporary setfacl. Remove this rule and reload/reconnect to revoke it.

## 3 — PAM, password fallback first

**Safety rule #1: keep an open `sudo -i` root terminal throughout PAM testing.**
Do not close it until password-only sudo and lock-screen recovery work. Test
`/etc/pam.d/sudo` **first in a second terminal**, before touching hyprlock.
Back up each file before editing (repeat only for files you actually change):

```sh
sudo cp -a /etc/pam.d/sudo /etc/pam.d/sudo.elanpress-before
sudoedit /etc/pam.d/sudo
```

Add this single line at the top, leaving **every existing password/account/session
line unchanged**:

```pam
auth      sufficient pam_fprintd.so
```

Repeat the backup/edit for `/etc/pam.d/hyprlock` if choosing PAM fingerprints.
Optionally, after separate tests, apply the same line to
`/etc/pam.d/polkit-1` or `system-local-login`. The latter can affect greetd/TTY
login through included stacks: **leave greetd and shared login stacks unchanged
initially**. Do not add the line to every include level or use `required`.

- Success at `sufficient` short-circuits subsequent **auth** modules; account and
  session policy still applies. Failure/unavailable reader/scan timeout continues
  to the original password stack (`pam_unix.so`, commonly through includes).
- For sudo, test fingerprint success, wrong finger, timeout and password fallback
  with `sudo -k; sudo -v`. Ctrl-C can cancel a scan on terminal clients, but may
  cancel the whole sudo invocation depending on the client/version: **waiting for
  timeout/failure is the reliable PAM fallback test**, not Ctrl-C alone.
- A single PAM stack is serialized. With the PAM line in hyprlock, type the
  password **after fingerprint failure/timeout**; simultaneous password handling
  is not guaranteed. Test it before relying on fingerprint unlock. Password
  fallback assumes the unchanged original PAM stack was already working; no PAM
  edit can guarantee recovery from arbitrary misconfiguration.
- For truly simultaneous password/fingerprint in modern hyprlock, prefer its
  native `auth { pam { enabled = true } fingerprint { enabled = true } }`
  configuration instead. In that mode keep `/etc/pam.d/hyprlock` password-only
  (no pam_fprintd line), avoiding competing device claims. Never enable both
  fingerprint mechanisms together. Use the syntax documented for your version.

References: [pam_fprintd serialized PAM limitation](https://man.archlinux.org/man/pam_fprintd.8.en),
[hyprlock authentication](https://wiki.hypr.land/Hypr-Ecosystem/hyprlock/).

## 4 — Instant rollback

From the retained root terminal, this **one command** restores the files backed
up above (including removal of the newly added pam_fprintd lines):

```sh
for f in sudo hyprlock polkit-1 system-local-login; do test ! -f "/etc/pam.d/$f.elanpress-before" || cp -a -- "/etc/pam.d/$f.elanpress-before" "/etc/pam.d/$f"; done
```

Use these backups only if no subsequent unrelated PAM changes need preserving;
otherwise remove just the added `auth sufficient pam_fprintd.so` lines manually.
Also disable native hyprlock fingerprints if enabled. Confirm password-only sudo
and hyprlock before closing the root terminal. No reboot is required for PAM.

Then, from the normal user terminal, either remove both integration packages:

```sh
sudo pacman -Rns fprintd libfprint-elanpress-rust
```

or restore the official library (accept replacement of the conflicting local
package), retaining fprintd if wanted:

```sh
sudo pacman -S libfprint
```

If removal is blocked by dependencies, prefer restoring the official library;
never use `-Rdd`. Remove any manually opted-in udev rule/ACL separately. Package
removal does not erase fingerprint state or the GUI dictionary: delete prints
with `fprintd-delete "$USER"` while fprintd is installed if desired, and remove
your local dictionary/exports separately. These are biometric files; preserve
permissions and never copy them into the repository.
