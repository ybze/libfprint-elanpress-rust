<div align="center">

# 文档索引

[English](README.md) · **简体中文**

</div>

## 使用指南

- [`../README.zh-CN.md`](../README.zh-CN.md) — 项目介绍、安装与图形录入快速开始。
- [NixOS 与其他 Linux 发行版](installation.zh-CN.md) — NixOS 模块、使用 systemd 的发行版源码安装与回退。
- [`m4-arch-integration.md`](m4-arch-integration.md) — Arch Linux 安装、升级、系统引导录入、可选 `--direct` / FP3 命令行工具与软件包回退（English）。
- [`../packaging/arch/README.zh-CN.md`](../packaging/arch/README.zh-CN.md) — Arch 三分包 `PKGBUILD` 结构、升级规则、手指编号映射与隔离打包验证。

## 开发与技术文档

- [`development.zh-CN.md`](development.zh-CN.md) — 系统架构、核心实现概览、Nix 隔离构建与全部测试命令。
- [`architecture.md`](architecture.md) — 总体架构、模块边界与设计取舍。
- [`m5-fprintd.md`](m5-fprintd.md) — `io.github.ybze.Elanpress.Enrollment1` D-Bus 信号协议、隐私边界、客户端状态机及 Nix / 私有总线测试（English）。
- [`m3-mosaic.md`](m3-mosaic.md) — 两阶段五区域覆盖录入模型、`EPTPL001` 二进制模板编解码与 C ABI v2 约定（English）。
- [`m3-driver.md`](m3-driver.md) — `libfprint` 薄 C 驱动（`driver/elanpress/`）、亮灯前校准顺序、连拍时序与遥测格式（English）。
- [`m3-gui.md`](m3-gui.md) — GTK4 浅色引导界面布局、配色、状态机与本地存储安全守卫（English）。
- [`m2-offline.md`](m2-offline.md) — 原始 14-bit 信号诊断、稳态 5 帧融合、2D BLPOC / 细节匹配算法与离线评测基线（English）。
- [`capture.md`](capture.md) — 独立 14-bit 原始帧 USB 采集工具（`elanpress-capture`）与 `EPREC001` 格式说明（English）。

## 前期方案调研记录

在开发 `elanpress-core` 之前，针对 ELAN `04f3:0c4d`（FW `0x0187`、`150×52`）评估既有方案的实验记录：

- [`elanpress-test.md`](elanpress-test.md) — 原版 `filip-rs/libfprint`（`elanpress`，提交 `157f5d68`）独立验证，以及同指验证 0/7 拒识的离线排查。
- [`mr530-test.md`](mr530-test.md) — `libfprint` MR !530（`elan` 预扫描按压模式）测试记录，以及停止继续修补 `0xaf`/`0xcc` 状态码的原因。
