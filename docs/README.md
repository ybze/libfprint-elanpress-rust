<div align="center">

# Documentation Index

**English** · [简体中文](README.zh-CN.md)

</div>

## For users

- [`../README.md`](../README.md) — Project overview, installation, and enrollment quick start.
- [NixOS and other Linux distributions](installation.md) — NixOS module, systemd source installation, and rollback.
- [`m4-arch-integration.md`](m4-arch-integration.md) — Arch Linux installation, upgrades, guided enrollment, optional `--direct` / FP3 CLI tools, and package rollback.
- [`../packaging/arch/README.md`](../packaging/arch/README.md) — Split Arch `PKGBUILD` layout, upgrade rules, finger-slot mappings, and isolated packaging checks.

## For developers

- [`development.md`](development.md) — Architecture, pipeline summary, Nix isolated builds, and test suite commands.
- [`architecture.md`](architecture.md) — Overall architecture, component boundaries, and design rationale (中文).
- [`m5-fprintd.md`](m5-fprintd.md) — `io.github.ybze.Elanpress.Enrollment1` D-Bus signal contract, privacy boundary, client lifecycle, and private-bus / Nix tests.
- [`m3-mosaic.md`](m3-mosaic.md) — Two-phase five-region enrollment model, `EPTPL001` binary template codec, and C ABI v2 contract.
- [`m3-driver.md`](m3-driver.md) — Thin C `libfprint` adapter (`driver/elanpress/`), pre-LED calibration sequence, burst timing, and telemetry.
- [`m3-gui.md`](m3-gui.md) — GTK4 light-mode guided UI design, color palette, state machine, and local storage guards.
- [`m2-offline.md`](m2-offline.md) — Raw 14-bit signal diagnostics, steady-5 fusion, 2D BLPOC/detail matcher design, and offline evaluation baseline.
- [`capture.md`](capture.md) — Standalone 14-bit raw USB capture CLI (`elanpress-capture`) and `EPREC001` dataset format.

## Historical evaluation notes

Records of earlier approaches tested on ELAN `04f3:0c4d` (FW `0x0187`, `150×52`) before building `elanpress-core`:

- [`elanpress-test.md`](elanpress-test.md) — Evaluation of upstream `filip-rs/libfprint` (`elanpress`, commit `157f5d68`) and offline root-cause analysis of 0/7 genuine verification (中文).
- [`mr530-test.md`](mr530-test.md) — Evaluation of `libfprint` MR !530 (`elan` pre-scan press mode) and why pre-scan `0xaf`/`0xcc` patching was discontinued (中文).
