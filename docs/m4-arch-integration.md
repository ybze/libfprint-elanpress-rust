# Arch Linux installation, enrollment, and rollback

This guide covers installation, enrollment, verification and package recovery for the ELAN `04f3:0c4d` reader on Arch Linux. For system or application authentication, follow the relevant distribution or application documentation.

## Pre-flight (manual, before system integration)

- Know your password; verify a usable TTY and keep password authentication intact.
- Keep an authenticated recovery terminal open during upgrades. Back up any custom `/etc/fprintd.conf` first.
- Test enrollment, verification, different-finger rejection and suspend/resume on your reader. Isolated tests do not establish biometric accuracy.
- For isolated build checks and the D-Bus contract see [Guided system enrollment over fprintd](m5-fprintd.md).

## 1 — Install or upgrade the local package set (manual opt-in)

From the repository root, in a normal Arch shell with `base-devel` and `git` (not Nix):

```sh
cd packaging/arch
makepkg -si
```

Install **all three together**. `libfprint-elanpress-rust` provides `libfprint` and its SONAME with **only** the `elanpress` driver. `fprintd-elanpress` replaces the official daemon, CLI tools, and PAM module while retaining the standard bus name, service, storage layout, and Polkit actions. `elanpress-enroll-gui` provides the GTK4 enrollment GUI and optional standalone FP3 CLI tools. Review the replacement prompts before confirming (if upgrading from `v0.1.0`, installing all three together transfers `/usr/bin/elanpress-*` ownership cleanly). No login configuration or custom USB rule is installed.

If an old daemon is still running, finish active scans, close fingerprint clients and wait for its idle exit before trying the new GUI. If necessary, after an upgrade only, run `sudo systemctl try-restart fprintd.service` when no authentication is in progress. Normal enrollment uses D-Bus activation, not a manual service stop.

## 2 — Guided system enrollment

Run as yourself from any directory:

```sh
elanpress-enroll-gui
```

1. Choose a finger. If that slot already has a print, run **Test Verify** first — existing `elanpress` templates in `/var/lib/fprint` remain compatible. A local-only `prints.variant` file is **not** a system enrollment.
2. For a first trial use a different, unused finger. Select **Enroll** and authorize if prompted. If the reader is busy during Polkit authentication, use the password fallback. **Keep existing** is the default for an occupied slot. Confirming **Replace** lets upstream `EnrollStart` remove the old print before the new one is ready; cancellation or failure does not restore it.
3. Follow the prompts. The first touch may be a duplicate check. Wait for **All set!**, then try **Test Verify**. The device is released between actions. Confirm a different finger fails when testing that same slot. Repeat after suspend/resume.
4. Optional independent check, using fprintd's full finger name (example for the right middle finger):

```sh
fprintd-verify --finger right-middle-finger
```

`fprintd-enroll` remains available as a terminal alternative without graphical guidance (note that it does **not** show the GUI's replacement warning).

### Development only: direct USB mode and manual FP3 export/import
Use `--direct` **only** to work with a separate test dictionary. Run outside the repository. Identify the exact `04f3:0c4d` node with `lsusb`, wait for other clients to release the reader, and temporarily authorize only that device:

```sh
node=/dev/bus/usb/BBB/DDD   # replace with the actual ELAN node, not these letters
sudo setfacl -m "u:$USER:rw" "$node"
cd "$HOME"
elanpress-enroll-gui --direct --finger right-middle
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
fprintd-verify --finger right-middle-finger
```

The exporter validates libfprint FP3 identity/finger and byte-exact
serialize/deserialize round-trip. The importer validates a private snapshot,
stops an active fprintd before publication, and writes
`/var/lib/fprint/$USER/elanpress/0/8` atomically, root:root 0600 with root:root
0700 directories. Next D-Bus use reactivates fprintd. Right-little is `a`, not
`10`; all mappings are in the [packaging README](../packaging/arch/README.md#finger-slot-mappings). Reimport replaces that finger
only; metadata username does not override the explicit `--user` destination.
Do not put real dictionaries, exports, screenshots or debug logs into git.
The local GUI dictionary remains after deleting the temporary export.

For the isolated project launcher see [GTK4 guided UI](m3-gui.md). Never run the GUI as root.

## 3 — Package rollback

Confirm password access before removing packages. To return to the official packages, first remove the GUI (which requires the patched service), then install the official packages together. Review the replacement prompts:

```sh
sudo pacman -R elanpress-enroll-gui
sudo pacman -S fprintd libfprint
sudo systemctl try-restart fprintd.service
```

If you prefer to keep the custom driver with stock `fprintd` (without the guided GUI), remove `elanpress-enroll-gui` and install official `fprintd`. Official `libfprint` cannot use custom `elanpress` templates. Never use `-Rdd`. Package
removal does not erase fingerprint state or the GUI dictionary: delete prints
with `fprintd-delete "$USER"` while fprintd is installed if desired, and remove
your local dictionary/exports separately. These are biometric files; preserve
permissions and never copy them into the repository.
