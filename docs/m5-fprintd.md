# Guided system enrollment over fprintd (M5)

The installed GTK app is a peer of `fprintd-enroll`, not its replacement. Only the daemon opens the sensor, runs the driver, checks Polkit authorization, and stores system prints. No new privileged helper, bus name, writable API or authorization rule is required. The normal flow does not open a local dictionary, export an FP3 file, or request USB permissions.

## Interface contract

`patches/fprintd-1.94.5-elanpress.patch` applies to [fprintd v1.94.5](https://gitlab.freedesktop.org/libfprint/fprintd/-/tree/b54a007ccf58ac0ae074c7151b223f35cbd17306). `src/manager.c` exports `io.github.ybze.Elanpress.Enrollment1` alongside `net.reactivated.Fprint.Device` on the same object **only** for the `elanpress` driver. Both interfaces are compiled with the same `gdbus-codegen` invocation so that the generated object skeleton knows both. Removal follows the original object lifecycle. The extension has no properties or methods.

| Signal | Arguments | When sent |
| --- | --- | --- |
| `CoverageChanged` | `u accepted`, `y guidance`, `ad sectors` | One complete snapshot after an accepted press, including the last one. Direction travels with the snapshot so a new target cannot be paired with old coverage. |
| `RetryReasonChanged` | `y guidance`, `s reason` | A recognized driver retry, before its standard retry status. No coverage credit. |

`accepted` is internal telemetry (1–24), not a displayed count. `guidance` is 0 for center, 1–8 clockwise from up, 9 for complete. `sectors` has exactly nine finite values in [0,1] in the same center/clockwise order. Center and four cardinal edges drive the display; diagonals are derived. This represents the engine's credited regions, **not** measured anatomical coverage. The UI never infers them from elapsed time or `num-enroll-stages`.

The daemon accepts the driver's coverage-driven `(uuuyddd(ddddddddd))` progress `FpPrint` only, not a serialized template. The retry suffix is mapped to an allowlist: `duplicate`, `low-contact`, `too-short`, `blurry`, `no-overlap`, `other`. Unrecognized telemetry is omitted, leaving standard status reporting intact. There is no arbitrary message, pose, image, grid, feature vector, username, score or template in the new signals. `duplicate` means a repeated patch, whereas the standard terminal `enroll-duplicate` means an already enrolled fingerprint.

`src/device.c` requires a live, uncancelled enrollment and a claimed session with a unique sender name. It passes that name as the explicit destination to `g_dbus_connection_emit_signal`, **not** the generated broadcast emitter. There is no replay/cache. Ordinary second clients still see the same standard signals as before but not the extra guidance. This does not protect against a privileged bus monitor.

## Client lifecycle

`tools/elanpress-enroll-gui/fprintd_client.c` handles one asynchronous operation per private connection to the system bus. The app starts idle with a ten-finger selector. `--finger right-middle` preselects that slot; `--verify` requests a verification test immediately. Finger names are converted to fprintd's full names, e.g. `right-middle-finger` but `right-thumb`.

1. Activate `net.reactivated.Fprint` if necessary, bind to its unique owner, call `GetDevices` and introspect candidate paths. Require the expected signal signatures. Missing service/extension, a busy reader or denied authorization is an error, not a fallback to direct USB.
2. `Claim("")` and `ListEnrolledFingers("")` operate on the caller. An existing slot ends the initial enrollment request **before** `EnrollStart`: release, close the connection and ask whether to replace it. Cancel/close/default preserves it. Explicit replacement starts a fresh claim. **Upstream deletes the old print at the start of replacement; failure afterwards cannot roll it back.** A verification request never takes this replacement path.
3. Subscribe before `EnrollStart`/`VerifyStart` so that even signals preceding the method reply are handled. Accept events only from the bound service and device. `finger-needed` and `finger-present` control place/hold/lift. Standard `enroll-stage-passed` can mean a duplicate check, not a new patch. A rich retry and the following standard retry cause only one visual response. Standard-only retries still work.
4. The server forwards the final coverage snapshot **before** the upstream 100% stage filter. A full snapshot is **not** a successful save. Wait for standard `EnrollStatus("enroll-completed", true)` after persistence; verification uses `VerifyStatus`. A match is a test result, not a credential issued to other applications.
5. On completion or cancellation, stop the operation and release the claim as applicable, then close the connection. Watch owner loss, connection closure and `ObjectManager.InterfacesRemoved`. No polling or claim while idle. A fresh operation cannot receive callbacks as the previous client.

The isolated project launcher still uses direct libfprint. Installed `--direct` explicitly selects this development path. `--export-fp3` and `--validate-fp3` are local, headless compatibility tools; they do not extract system fingerprints. See the [Arch guide](m4-arch-integration.md) for installation, live acceptance and rollback.

## Verification boundaries

The Nix integration test needs the two [pinned Git objects](../packaging/arch/README.md#pinned-sources-and-offline-build) locally. From the project root, clone **only missing trees** (no checkout/reset of existing work):

```sh
git clone --no-checkout https://github.com/filip-rs/libfprint.git work/elanpress
git -C work/elanpress checkout --detach 157f5d68a5a9abe610a0841165fcd814ba4c3b3d
git clone --branch v1.94.5 --depth=1 https://gitlab.freedesktop.org/libfprint/fprintd.git work/fprintd-1.94.5
```

### Nix end-to-end test (no installation)

```sh
./scripts/test-m5-nix.sh
```

The script selects `nix develop .#m5` (first use may fetch Nix dependencies). Nix alone does **not** isolate USB or the host buses. This test separately disables USB discovery in a disposable libfprint source copy, replaces device initialization and transfers with synthetic 14-bit frames, and runs the actual driver capture logic and Rust engine. It checks the daemon and GUI test binary resolve that library. Never install any test build under `target/m5-nix/`.

Two private buses, mock Polkit and logind, a private GTK Broadway display and a temporary `STATE_DIRECTORY` isolate the run. One `EnrollStart` authorization warning is intentional. The test drives the GTK controls, checks center/edge and retry events, cancels replacement, verifies the result, restarts the local daemon, then uses unmodified CLI tools to list, verify and check duplicate rejection. Only the test daemon sees the synthetic FP3; state is discarded on exit.

The separate `waves` pattern must return `verify-no-match`. The `field35` stress probe changes the ridge parameters while reusing the enrollment formula and detail term. It has produced a **match** against the synthetic gallery. The script reports that collision as a warning, not a passing rejection. Neither probe measures real-finger FAR. This run does not exercise physical capture, real authorization, service activation, PAM or a package upgrade.

### Nix isolated live-sensor test (no installation)

To exercise the real ELAN `04f3:0c4d` sensor over a private system bus with patched `fprintd`, stock CLI tools and the installed-mode GTK4 GUI — without installing packages or touching `/var/lib/fprint` or host `fprintd.service`:

```sh
./scripts/run-m5-live-nix.sh          # prints exact single-node setfacl if needed, then launches GUI
./scripts/run-m5-live-nix.sh list     # fresh private fprintd + stock fprintd-list
./scripts/run-m5-live-nix.sh verify -f right-index-finger
```

Templates stay under `private/m5-live/state` (`0700`/`0600`). Optional `--debug` writes `G_MESSAGES_DEBUG="libfprint fprintd"` output to `private/m5-live/daemon.log` (`0600`). Revoke the temporary USB ACL with `sudo setfacl -x u:$USER /dev/bus/usb/BBB/DDD` afterwards.

### Component and packaging tests

From the repository root, as an unprivileged user in an Arch shell:

```sh
./scripts/test-fprintd-extension.sh   # host libfprint-2 development files, Meson, Polkit, dbus-daemon
./scripts/test-fprintd-client.sh      # GIO and dbus-daemon
./scripts/build-gui-isolated.sh       # enters the existing offline Nix environment
./scripts/test-m4-packaging.sh        # Nix staging of library, GUI, legacy bridge
./scripts/test-m5-packaging.sh        # Arch makepkg, without installation
```

The service tests compile patched `device.c` and use synthetic data on private buses, including a bus with system-style message rules. They exercise the actual D-Bus handler with mocked authorization and acquisition. The separate client tests use a mock service on a private bus. Neither is a live Polkit/PAM, hardware or upgrade test. Never run these checks as root or substitute a real system bus. See [manual acceptance](m4-arch-integration.md#2--guided-system-enrollment) before relying on authentication.
