#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Build and run the isolated M5 live ELAN 04f3:0c4d test environment.

Build products live under target/m5-nix-live/. Biometric templates live under
private/m5-live/state. The host system bus and host fprintd are never used or
modified.
"""

from __future__ import annotations

import contextlib
import hashlib
import os
from pathlib import Path
import pwd
import resource
import shlex
import shutil
import signal
import stat
import subprocess as sp
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parent.parent
TARGET = ROOT / "target" / "m5-nix-live"
SERVICE_SRC = TARGET / "service-src"
SERVICE_BUILD = TARGET / "service-build"
PREFIX = TARGET / "prefix"
GUI_EXE = TARGET / "elanpress-enroll-gui"
STAMP = TARGET / "build.stamp"

LIB_DIR = ROOT / "work" / "elanpress" / "build-rust-nix" / "libfprint"
LIB = LIB_DIR / "libfprint-2.so"
FPRINTD = ROOT / "work" / "fprintd-1.94.5"
FPRINTD_BASE = "b54a007ccf58ac0ae074c7151b223f35cbd17306"
PATCH = ROOT / "patches" / "fprintd-1.94.5-elanpress.patch"
MESON_UNINSTALLED = ROOT / "work" / "elanpress" / "build-rust-nix" / "meson-uninstalled"
GUI_DIR = ROOT / "tools" / "elanpress-enroll-gui"
GUI_SOURCES = (
    "main.c",
    "fprintd_client.c",
    "gui_state.c",
    "gui_render.c",
    "storage_helper.c",
    "demo.c",
)
BUILD_RECIPE_VERSION = "m5-nix-live-v1"
SENTINEL_SYSTEM_BUS = "unix:path=/nonexistent/m5-live-no-host-bus"
DAEMON_BUS_NAME = "net.reactivated.Fprint"
ELAN_VENDOR = "04f3"
ELAN_PRODUCT = "0c4d"
SUBCOMMANDS = {"gui", "list", "verify", "enroll", "delete"}

USAGE = """Usage: scripts/run-m5-live-nix.sh [GLOBAL-OPTIONS] [COMMAND [ARGS...]]

Isolated M5 live test for the real ELAN 04f3:0c4d sensor.

Commands:
  gui [GUI-ARGS...]       Run the real GTK4 enrollment GUI (default command).
                          Example: --finger right-index
  list                    Run stock fprintd-list "$USER"
  verify [VERIFY-ARGS...] Run stock fprintd-verify, e.g. -f right-index-finger
  enroll [ENROLL-ARGS...] Run stock fprintd-enroll, e.g. -f right-index-finger
  delete                  Run stock fprintd-delete "$USER"

Global options:
  --build-only            Build and verify library linkage, then exit.
  --rebuild               Force rebuild even if the build cache stamp matches.
  --debug                 Enable libfprint/fprintd debug in private/m5-live/daemon.log.
  --deny-enroll           Mock polkit allows verify only (denies enroll).
  -h, --help              Show this help and exit.
Template storage: private/m5-live/state (0700), never /tmp or /var/lib/fprint.
"""


class UsageError(Exception):
    pass


def refuse_root() -> None:
    if os.geteuid() == 0:
        sys.exit("Refusing root; run as your ordinary user.")


def apply_limits() -> None:
    os.umask(0o077)
    try:
        resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    except (ValueError, OSError):
        pass


def current_user() -> str:
    return os.environ.get("USER") or pwd.getpwuid(os.geteuid()).pw_name


def parse_args(argv: list[str]):
    flags = {
        "rebuild": False,
        "debug": False,
        "deny_enroll": False,
        "build_only": False,
    }
    if not argv:
        return "gui", [], flags
    if argv[0] in ("-h", "--help"):
        return "help", [], flags

    rest: list[str] = []
    for arg in argv:
        if arg == "--rebuild":
            flags["rebuild"] = True
        elif arg == "--debug":
            flags["debug"] = True
        elif arg == "--deny-enroll":
            flags["deny_enroll"] = True
        elif arg == "--build-only":
            flags["build_only"] = True
        elif arg in ("-h", "--help") and not rest:
            return "help", [], flags
        else:
            rest.append(arg)

    if flags["build_only"]:
        if rest:
            raise UsageError("--build-only cannot be combined with a command or arguments")
        return "build-only", [], flags

    if rest and rest[0] in SUBCOMMANDS:
        mode = rest.pop(0)
    else:
        mode = "gui"
    return mode, rest, flags


def remove_path(path: Path) -> None:
    if path.is_symlink() or path.is_file():
        path.unlink()
    elif path.exists():
        shutil.rmtree(path)


def build_stamp_value() -> str:
    h = hashlib.sha256()
    h.update(BUILD_RECIPE_VERSION.encode())
    h.update(b"\0patch\0")
    h.update(PATCH.read_bytes())
    h.update(b"\0gui\0")
    for path in sorted(GUI_DIR.iterdir()):
        if path.is_file() and path.suffix in (".c", ".h"):
            h.update(path.name.encode())
            h.update(b"\0")
            h.update(path.read_bytes())
            h.update(b"\0")
    h.update(b"\0libfprint\0")
    st = LIB.stat()
    resolved = LIB.resolve()
    h.update(str(resolved).encode())
    h.update(b"\0")
    h.update(f"{st.st_size}:{st.st_mtime_ns}".encode())
    h.update(b"\0")
    h.update(hashlib.sha256(LIB.read_bytes()).hexdigest().encode())
    return h.hexdigest()


def required_outputs() -> list[Path]:
    return [
        SERVICE_SRC / "tests" / "dbusmock" / "polkitd.py",
        SERVICE_BUILD / "src" / "fprintd",
        SERVICE_BUILD / "utils" / "fprintd-list",
        SERVICE_BUILD / "utils" / "fprintd-verify",
        SERVICE_BUILD / "utils" / "fprintd-enroll",
        SERVICE_BUILD / "utils" / "fprintd-delete",
        PREFIX / "etc" / "fprintd.conf",
        GUI_EXE,
    ]


def run_checked(argv: list[str], **kwargs) -> sp.CompletedProcess:
    return sp.run(argv, check=True, **kwargs)


def verify_linkage() -> None:
    expected = LIB.resolve()
    for exe in (SERVICE_BUILD / "src" / "fprintd", GUI_EXE):
        if not exe.is_file():
            raise RuntimeError(f"Missing build output: {exe}")
        result = sp.run(
            ["ldd", str(exe)], capture_output=True, text=True, check=False
        )
        if result.returncode != 0:
            raise RuntimeError(
                f"ldd failed for {exe}: {result.stderr or result.stdout}"
            )
        resolved = None
        for line in result.stdout.splitlines():
            if "libfprint-2.so" not in line:
                continue
            parts = line.split()
            if "=>" in parts:
                idx = parts.index("=>")
                if idx + 1 < len(parts) and parts[idx + 1] != "not":
                    resolved = parts[idx + 1]
            break
        if not resolved:
            raise RuntimeError(f"{exe} does not resolve libfprint-2.so")
        resolved_path = Path(resolved)
        resolved_real = resolved_path.resolve()
        forbidden_prefix = str(ROOT / "target" / "m5-nix") + "/"
        if (
            resolved_real != expected
            or str(resolved_path).startswith(forbidden_prefix)
            or str(resolved_real).startswith("/usr/")
        ):
            raise RuntimeError(
                f"Wrong libfprint for {exe}: {resolved} -> {resolved_real}; "
                f"expected {expected}"
            )
        print(f"PASS: {exe.relative_to(ROOT)} -> {resolved_real}")


def build_runtime(rebuild: bool) -> None:
    if not FPRINTD.is_dir():
        raise RuntimeError(f"Missing fprintd source repository: {FPRINTD}")
    if not PATCH.is_file():
        raise RuntimeError(f"Missing patch: {PATCH}")

    TARGET.mkdir(parents=True, exist_ok=True)
    if not LIB.is_file():
        builder = ROOT / "scripts" / "build-libfprint-isolated.sh"
        print(
            f"Missing isolated libfprint-2.so; running {builder.relative_to(ROOT)}",
            flush=True,
        )
        if not builder.is_file():
            raise RuntimeError(f"Missing builder: {builder}")
        env = os.environ.copy()
        run_checked([str(builder)], env=env, cwd=str(ROOT))
    if not LIB.is_file():
        raise RuntimeError(f"Still missing isolated libfprint: {LIB}")

    expected_stamp = build_stamp_value()
    if (
        not rebuild
        and STAMP.is_file()
        and STAMP.read_text().strip() == expected_stamp
        and all(path.exists() for path in required_outputs())
    ):
        print(f"Build cache hit: {TARGET.relative_to(ROOT)}")
        verify_linkage()
        return

    print(f"Building M5 live runtime in {TARGET.relative_to(ROOT)}", flush=True)
    if STAMP.exists():
        STAMP.unlink()
    for path in (SERVICE_SRC, SERVICE_BUILD, PREFIX, GUI_EXE):
        if path.exists() or path.is_symlink():
            remove_path(path)

    SERVICE_SRC.mkdir(parents=True, mode=0o700)

    # Extract a clean pinned fprintd tree and apply the elanpress extension.
    archive = sp.run(
        ["git", "-C", str(FPRINTD), "archive", FPRINTD_BASE],
        capture_output=True,
        check=True,
    ).stdout
    run_checked(["tar", "-xC", str(SERVICE_SRC)], input=archive)
    with PATCH.open("rb") as patch_file:
        run_checked(
            ["patch", "--batch", "--fuzz=0", "-p1", "-d", str(SERVICE_SRC)],
            stdin=patch_file,
        )

    (PREFIX / "etc").mkdir(parents=True, mode=0o700)
    conf_dst = PREFIX / "etc" / "fprintd.conf"
    shutil.copyfile(SERVICE_SRC / "data" / "fprintd.conf", conf_dst)
    os.chmod(conf_dst, 0o600)

    env = os.environ.copy()
    previous_pkg = env.get("PKG_CONFIG_PATH", "")
    env["PKG_CONFIG_PATH"] = f"{MESON_UNINSTALLED}:{previous_pkg}"
    isolated_prefix = sp.run(
        ["pkg-config", "--variable=prefix", "libfprint-2"],
        env=env,
        capture_output=True,
        text=True,
        check=True,
    ).stdout.strip()
    expected_prefix = ROOT / "work" / "elanpress" / "build-rust-nix"
    if Path(isolated_prefix).resolve() != expected_prefix.resolve():
        raise RuntimeError(
            f"pkg-config resolved libfprint-2 to {isolated_prefix}, "
            f"expected {expected_prefix}"
        )

    build_steps = [
        [
            "meson",
            "setup",
            str(SERVICE_BUILD),
            str(SERVICE_SRC),
            f"--prefix={PREFIX}",
            "--sysconfdir=etc",
            "-Dpam=false",
            "-Dsystemd=false",
            "-Dgtk_doc=false",
            "-Dman=false",
        ],
        ["meson", "compile", "-C", str(SERVICE_BUILD)],
    ]

    # Compile the real installed-style GUI against the real isolated libfprint.
    pkg_flags = sp.run(
        [
            "pkg-config",
            "--cflags",
            "--libs",
            "gtk4",
            "cairo",
            "pangocairo",
            "glib-2.0",
            "gio-2.0",
            "gusb",
        ],
        env=env,
        capture_output=True,
        text=True,
        check=True,
    ).stdout.split()
    work_libfprint = ROOT / "work" / "elanpress"
    gui_sources = [GUI_DIR / name for name in GUI_SOURCES]
    build_steps.append(
        [
            "cc",
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-DELANPRESS_INSTALLED_BUILD=1",
            f"-I{GUI_DIR}",
            f"-I{work_libfprint / 'libfprint'}",
            f"-I{LIB_DIR}",
            f"-I{ROOT / 'driver' / 'elanpress'}",
            f"-I{ROOT / 'crates' / 'elanpress-core' / 'include'}",
            f"-I{work_libfprint / 'libfprint' / 'nbis' / 'include'}",
            f"-I{work_libfprint / 'libfprint' / 'nbis' / 'libfprint-include'}",
            *[str(src) for src in gui_sources],
            str(LIB_DIR / "libfprint-2.so"),
            f"-Wl,-rpath,{LIB_DIR}",
            *pkg_flags,
            "-lm",
            "-o",
            str(GUI_EXE),
        ]
    )

    for step in build_steps:
        run_checked(step, env=env, cwd=str(ROOT))

    missing = [path for path in required_outputs() if not path.exists()]
    if missing:
        raise RuntimeError(f"Build did not produce: {', '.join(map(str, missing))}")
    verify_linkage()
    STAMP.write_text(expected_stamp + "\n")
    os.chmod(STAMP, 0o600)


def find_unique_device() -> Path:
    base = Path("/sys/bus/usb/devices")
    if not base.is_dir():
        raise RuntimeError("Missing /sys/bus/usb/devices; cannot locate 04f3:0c4d")
    found: dict[tuple[int, int], Path] = {}
    for entry in sorted(base.iterdir()):
        try:
            vendor = (entry / "idVendor").read_text().strip().lower()
            product = (entry / "idProduct").read_text().strip().lower()
        except OSError:
            continue
        if vendor != ELAN_VENDOR or product != ELAN_PRODUCT:
            continue
        try:
            bus = int((entry / "busnum").read_text().strip(), 10)
            dev = int((entry / "devnum").read_text().strip(), 10)
        except (OSError, ValueError) as exc:
            raise RuntimeError(f"Invalid bus/device numbers for {entry}: {exc}") from exc
        found.setdefault((bus, dev), entry)

    if not found:
        raise RuntimeError(
            "ELAN 04f3:0c4d not found in /sys/bus/usb/devices; refusing to continue"
        )
    if len(found) != 1:
        nodes = ", ".join(
            f"{bus:03d}/{dev:03d}" for bus, dev in sorted(found)
        )
        raise RuntimeError(
            f"Multiple ELAN 04f3:0c4d devices found ({nodes}); "
            "connect only one sensor for this test"
        )
    bus, dev = next(iter(found))
    node = Path(f"/dev/bus/usb/{bus:03d}/{dev:03d}")
    if not node.exists():
        raise RuntimeError(f"USB device node does not exist: {node}")
    return node


def host_fprintd_active() -> str | None:
    proc_root = Path("/proc")
    if proc_root.is_dir():
        for entry in proc_root.iterdir():
            if not entry.name.isdigit():
                continue
            try:
                comm = (entry / "comm").read_text().strip()
            except OSError:
                continue
            if comm == "fprintd":
                return f"fprintd process {entry.name}"

    systemctl = shutil.which("systemctl")
    if not systemctl:
        for candidate in ("/usr/bin/systemctl", "/bin/systemctl"):
            if Path(candidate).exists():
                systemctl = candidate
                break
    if systemctl:
        result = sp.run(
            [systemctl, "is-active", "--quiet", "fprintd.service"],
            stdout=sp.DEVNULL,
            stderr=sp.DEVNULL,
            check=False,
        )
        if result.returncode == 0:
            return "systemctl is-active fprintd.service"
    return None


def check_host_fprintd() -> None:
    reason = host_fprintd_active()
    if reason:
        raise RuntimeError(
            f"Host fprintd is active ({reason}).\n"
            "Wait about 30 seconds for it to exit while idle, or close other "
            "fingerprint applications, then retry.\n"
            "Refusing to stop or modify the host service."
        )


def ensure_private_state() -> Path:
    private = ROOT / "private"
    live = private / "m5-live"
    state = live / "state"
    for path in (private, live, state):
        try:
            st = os.lstat(path)
        except FileNotFoundError:
            os.mkdir(path, 0o700)
            st = os.lstat(path)
        if stat.S_ISLNK(st.st_mode):
            raise RuntimeError(f"Refusing symlink in private storage path: {path}")
        if not stat.S_ISDIR(st.st_mode):
            raise RuntimeError(f"Private storage path is not a directory: {path}")
        if stat.S_IMODE(st.st_mode) != 0o700:
            os.chmod(path, 0o700)
    return state


def check_acl(node: Path) -> None:
    if os.access(node, os.R_OK | os.W_OK):
        return
    user = current_user()
    sys.stderr.write(
        f"USB node {node} lacks read/write permission for {user}.\n"
        "Grant only this device for the test:\n"
        f"  sudo setfacl -m u:{user}:rw {node}\n"
        "After testing, revoke it:\n"
        f"  sudo setfacl -x u:{user} {node}\n"
    )
    raise SystemExit(1)


@contextlib.contextmanager
def short_private_system_bus():
    # Ensure no fallback to the host system bus before dbusmock takes over.
    os.environ["DBUS_SYSTEM_BUS_ADDRESS"] = SENTINEL_SYSTEM_BUS
    from dbusmock import BusType, PrivateDBus

    original_mkdtemp = tempfile.mkdtemp

    def short_mkdtemp(*_args, **_kwargs):
        return original_mkdtemp(prefix="m5-live-dbus-", dir="/tmp")

    tempfile.mkdtemp = short_mkdtemp
    try:
        bus = PrivateDBus(BusType.SYSTEM)
    finally:
        tempfile.mkdtemp = original_mkdtemp

    try:
        with bus as active:
            yield active
    finally:
        bus.stop()
        os.environ["DBUS_SYSTEM_BUS_ADDRESS"] = SENTINEL_SYSTEM_BUS


@contextlib.contextmanager
def daemon_output(debug: bool):
    if not debug:
        yield sp.DEVNULL
        return
    path = ROOT / "private" / "m5-live" / "daemon.log"
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC | os.O_NOFOLLOW, 0o600)
    os.fchmod(fd, 0o600)
    with os.fdopen(fd, "wb", closefd=True) as stream:
        yield stream


@contextlib.contextmanager
def spawned_process(argv, *, env, stdout, stderr):
    proc = sp.Popen(argv, env=env, stdout=stdout, stderr=stderr, cwd=str(ROOT))
    try:
        yield proc
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=3)
            except sp.TimeoutExpired:
                proc.kill()
                proc.wait()


def wait_for_daemon(bus, proc: sp.Popen) -> None:
    import dbus

    connection = dbus.bus.BusConnection(bus.address)
    try:
        deadline = time.monotonic() + 10
        while not connection.name_has_owner(DAEMON_BUS_NAME):
            if proc.poll() is not None:
                raise RuntimeError(
                    f"Private fprintd exited early (status {proc.returncode})"
                )
            if time.monotonic() > deadline:
                raise RuntimeError("Timed out waiting for private fprintd")
            time.sleep(0.03)
    finally:
        try:
            connection.close()
        except AttributeError:
            pass


def run_client(argv: list[str], env: dict[str, str]) -> int:
    print("Running: " + " ".join(shlex.quote(part) for part in argv), flush=True)
    proc = sp.Popen(argv, env=env, cwd=str(ROOT))
    try:
        return proc.wait()
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=3)
            except sp.TimeoutExpired:
                proc.kill()
                proc.wait()


def run_live(mode: str, args: list[str], flags: dict) -> int:
    node = find_unique_device()
    check_host_fprintd()
    if mode not in SUBCOMMANDS:
        raise RuntimeError(f"Unsupported command: {mode}")
    if mode in ("gui", "verify", "enroll", "delete"):
        check_acl(node)
    user = current_user()
    state = ensure_private_state()

    service_src = SERVICE_SRC
    cli_dir = SERVICE_BUILD / "utils"
    daemon_argv = [str(SERVICE_BUILD / "src" / "fprintd"), "--no-timeout"]

    if mode == "gui":
        client_argv = [str(GUI_EXE), *args]
    elif mode == "list":
        client_argv = [str(cli_dir / "fprintd-list"), user, *args]
    elif mode == "verify":
        client_argv = [str(cli_dir / "fprintd-verify"), *args]
    elif mode == "enroll":
        client_argv = [str(cli_dir / "fprintd-enroll"), *args]
    else:
        client_argv = [str(cli_dir / "fprintd-delete"), user, *args]

    polkit_template = service_src / "tests" / "dbusmock" / "polkitd.py"
    if not polkit_template.is_file():
        raise RuntimeError(f"Missing polkit mock template: {polkit_template}")

    print("Starting isolated M5 live session:")
    print(f"  device: {node} (ELAN 04f3:0c4d)")
    print(f"  template storage: {state}")
    print(f"  after testing: sudo setfacl -x u:{user} {node}")
    print(
        "  polkit: "
        + ("verify only (--deny-enroll)" if flags["deny_enroll"] else "verify + enroll")
    )
    if flags["debug"]:
        print(f"  daemon log: {ROOT / 'private' / 'm5-live' / 'daemon.log'}")

    exit_code = 1
    try:
        with short_private_system_bus() as bus:
            from dbusmock import MOCK_IFACE, SpawnedMock

            actions = ["net.reactivated.fprint.device.verify"]
            if not flags["deny_enroll"]:
                actions.append("net.reactivated.fprint.device.enroll")

            with daemon_output(flags["debug"]) as out, contextlib.ExitStack() as stack:
                polkit = stack.enter_context(
                    SpawnedMock.spawn_with_template(
                        str(polkit_template),
                        stdout=sp.DEVNULL,
                        stderr=sp.DEVNULL,
                    )
                )
                stack.enter_context(
                    SpawnedMock.spawn_with_template(
                        "logind",
                        stdout=sp.DEVNULL,
                        stderr=sp.DEVNULL,
                    )
                )
                polkit.obj.SetAllowed(actions, dbus_interface=MOCK_IFACE)

                print(f"  private system bus: {bus.address}", flush=True)

                shared_env = os.environ.copy()
                shared_env["DBUS_SYSTEM_BUS_ADDRESS"] = bus.address
                shared_env["STATE_DIRECTORY"] = str(state)
                shared_env["FP_DRIVERS_ALLOWLIST"] = "elanpress"

                daemon_env = shared_env.copy()
                daemon_env.pop("G_MESSAGES_DEBUG", None)
                if flags["debug"]:
                    daemon_env["G_MESSAGES_DEBUG"] = "libfprint fprintd"

                daemon = stack.enter_context(
                    spawned_process(
                        daemon_argv,
                        env=daemon_env,
                        stdout=out,
                        stderr=out,
                    )
                )
                wait_for_daemon(bus, daemon)
                exit_code = run_client(client_argv, shared_env)
    finally:
        print("Stopped private M5 live session.")
        print(f"Template storage retained at: {ROOT / 'private' / 'm5-live' / 'state'}")
        print("Reminder: revoke the temporary USB ACL after testing:")
        print(f"  sudo setfacl -x u:{user} {node}", flush=True)
    return exit_code


def main() -> int:
    refuse_root()
    apply_limits()
    try:
        mode, args, flags = parse_args(sys.argv[1:])
    except UsageError as exc:
        sys.stderr.write(f"{exc}\n{USAGE}")
        return 2

    if mode == "help":
        sys.stdout.write(USAGE)
        return 0

    if mode == "build-only":
        try:
            build_runtime(flags["rebuild"])
        except (RuntimeError, sp.CalledProcessError, OSError) as exc:
            sys.stderr.write(f"ERROR: {exc}\n")
            return 1
        print("PASS: M5 live runtime built and linkage verified")
        return 0

    def _cleanup_signal(signum, _frame):
        raise SystemExit(128 + signum)

    signal.signal(signal.SIGTERM, _cleanup_signal)
    signal.signal(signal.SIGHUP, _cleanup_signal)

    try:
        build_runtime(flags["rebuild"])
        return run_live(mode, args, flags)
    except KeyboardInterrupt:
        return 130
    except SystemExit:
        raise
    except (RuntimeError, sp.CalledProcessError, OSError) as exc:
        sys.stderr.write(f"ERROR: {exc}\n")
        return 1


if __name__ == "__main__":
    sys.exit(main())
