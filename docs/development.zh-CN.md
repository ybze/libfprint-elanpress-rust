<div align="center">

# 开发者指南

[English](development.md) · **简体中文**

</div>

`libfprint-elanpress-rust` 的系统架构、核心模块、Nix 隔离开发环境与完整测试命令。

## 系统架构

```text
ELAN 04f3:0c4d（USB bulk EP 0x01 / 0x82 / 0x83，无 pre-scan）
  │
  ▼
driver/elanpress/               libfprint 薄 C 驱动（静态链接，0 导出 Rust 符号）
  │
  ▼
crates/elanpress-core/          纯 std Rust 核心（rlib + staticlib，C ABI v2）
  ├─ preprocess.rs                稳态 5 帧融合、直流无关 DoG/局部归一化、接触掩码
  ├─ fft.rs                       radix-2 2D FFT
  ├─ matcher.rs                   ±56° BLPOC + 全分辨率相位 + 切向细节 + 唯一性检验
  ├─ mosaic.rs                    两阶段覆盖录入模型（中心 + 四向边缘）
  ├─ template.rs                  EPTPL001 二进制编解码 + IEEE CRC32
  └─ ffi.rs                       cbindgen C ABI v2（include/elanpress_core.h）
  │
  ▼
fprintd-elanpress               设备独占、Polkit 授权、FP3 模板持久化
  ├─▶ 标准 fprintd 客户端         fprintd-enroll / fprintd-verify / fprintd-list / fprintd-delete
  └─▶ elanpress-enroll-gui        GTK4 引导前端（标准接口 + Enrollment1 单播信号）
```

工作区内的其他工具：
- `crates/elanpress-capture`：独立 14-bit `libusb` 原始帧探测、采集与检查工具（`EPREC001` 格式，输出严格限制在 `private/`）。
- `crates/elanpress-bench`：离线信号诊断、匹配组件消融和模板量化评测工具。

## 实现要点

| 阶段 | 实现说明 |
| --- | --- |
| **USB 传输层** | 沿用 `filip-rs/libfprint` 的无 `pre-scan` 帧差触碰检测（FW `0x0187` 上 `0x40 0x3f` pre-scan 易卡滞或返回未明 `0xaf`/`0xcc`）。 |
| **采集与预处理** | 在开启 LED（`0x40 0x31`）前执行硬件校准（`0x40 0x23` / `0x40 0x24`，卡滞时安全回退）；连拍 14-bit 原始帧（约 40.8 fps），选出运动最小的 5 帧融合（约 3.1 ms/次），再做直流无关的 DoG 带通与局部归一化，可应对全零或强不均匀传感器背景。 |
| **2D 混合匹配** | 纯 Rust 标准库 radix-2 2D FFT 频带限制相位相关（BLPOC，覆盖 `±56°` 旋转），联合全分辨率对齐相位、沿脊线/跨脊线峰值唯一性、细节与切向导数、`±1 px` 弹性块一致性及重叠面积置信度。固定阈值 `score > 0.70`，12–17 块模板在 4 线程下约 35–62 ms/次。 |
| **模板编解码** | 紧凑的 `EPTPL001` 二进制格式（`i8` 量化脊线场 + 1-bit 接触掩码，约 8.8 KB/块，17 块约 150 KB），带 IEEE CRC32 校验，封装在标准 `libfprint` `FP3` `FpPrint` 载荷内。 |
| **驱动与服务** | 零 crates.io 外部依赖（仅用 `std`）；薄 C 驱动静态链接 `libelanpress_core.a` 且零导出 Rust 符号。`fprintd-elanpress` 保留标准 D-Bus API，只为 `elanpress` 设备增加纯信号接口 `io.github.ybze.Elanpress.Enrollment1`，向当前已授权的录入客户端单播覆盖状态、方向和重试原因。 |
| **图形录入前端** | 浅色 GTK4 + Cairo 界面（`tools/elanpress-enroll-gui/`），两阶段覆盖引导（中心 5 份 + 四边各 3 份，共 17 单元）。安装版默认走 `fprintd` 系统总线；隔离开发构建和 `--direct` 直连 `libfprint`。 |

## 隔离开发与测试（Nix）

系统安装见 [NixOS 与其他 Linux 发行版](installation.zh-CN.md)。在仓库根目录执行以下命令可检查打包结果，不会启用系统服务：

```bash
nix flake check
nix develop .#m5 -c ./packaging/linux/build.sh --check
```

前者对 NixOS 模块求值，构建驱动、服务和录入界面，检查服务注册与链接路径，并渲染合成预览图。后者验证通用源码构建，退出时清理临时产物。两者均不测试真实系统授权或指纹传感器。

### 准备固定版本上游源码

驱动集成与 `fprintd` 联测需要在 `work/`（已 git 忽略）下放置两份固定提交的源码：

```bash
git clone --no-checkout https://github.com/filip-rs/libfprint.git work/elanpress
git -C work/elanpress checkout --detach 157f5d68a5a9abe610a0841165fcd814ba4c3b3d
git clone --branch v1.94.5 --depth=1 https://gitlab.freedesktop.org/libfprint/fprintd.git work/fprintd-1.94.5
```

### 系统引导录入联测（`.#m5` 环境）

```bash
# 合成设备端到端测试：虚拟传感器、私有 D-Bus、模拟 Polkit、GTK 与原版 CLI
./scripts/test-m5-nix.sh

# 隔离实机测试：使用真实 USB 传感器与私有总线，模板存放在 private/m5-live/state
./scripts/run-m5-live-nix.sh
./scripts/run-m5-live-nix.sh list
./scripts/run-m5-live-nix.sh verify -f right-index-finger
```

合成帧测试仅用于验证协议与集成逻辑，不能替代真实手指的识别与安全评测。切勿安装 `target/m5-nix/` 下的临时构建产物。

### 核心库、驱动、GUI 与打包检查

```bash
# 进入固定版本的开发环境
nix develop

# Rust 单元测试、严格 Clippy 与格式检查
cargo test --workspace --offline
cargo clippy --workspace --all-targets --offline -- -D warnings
cargo fmt --check

# 隔离编译 libfprint 驱动并运行单元测试、模拟 USB 与 ASan/UBSan 检查
./scripts/build-libfprint-isolated.sh

# 隔离编译 GTK4 GUI 并运行 ASan/UBSan 与无头 PNG 调色板校验
./scripts/build-gui-isolated.sh

# fprintd 扩展与客户端私有总线单元测试（Arch 宿主，需 meson/polkit/dbus-daemon）
./scripts/test-fprintd-extension.sh
./scripts/test-fprintd-client.sh

# 隔离打包校验（不安装、不使用 sudo）
./scripts/test-m4-packaging.sh   # Nix 暂存校验：库、GUI 与 FP3 序列化往返检查
./scripts/test-m5-packaging.sh   # Arch 宿主工具链：生成并审计全部 3 个 .pkg.tar.* 分包
```

无硬件时可直接预览引导录入动画：

```bash
./scripts/run-enroll-gui.sh --demo-window
```

## 隐私与测试约定

- 所有原始帧、模板、真实截图和调试日志仅存放在 `private/`（目录 `0700`、文件 `0600`、`umask 077`），绝不提交进 git。
- 不得盲目下调 `score > 0.70` 匹配阈值换取通过率；任何算法改动须同时核对本人通过率、异指拒识和分数间隔。
- 不要用 `sudo` 运行硬件测试脚本；仅对当前 USB 节点临时授予 ACL（`sudo setfacl -m u:$USER:rw /dev/bus/usb/BBB/DDD`），测完即撤销。

## 深入文档

架构、协议、离线信号评测与前期调研记录见 [`docs/README.zh-CN.md`](README.zh-CN.md)。
