<div align="center">

# libfprint-elanpress-rust

面向 Linux 的 **ELAN `04f3:0c4d`** 按压式指纹识别引擎、`libfprint` 驱动与 GTK4 图形引导录入工具。

ELAN `04f3:0c4d` · `150×52` · FW `0x0187` · Rust `std` + C

[English](README.md) · **简体中文**

</div>

| 指腹中心 | 四向边缘 | 录入完成 |
| :---: | :---: | :---: |
| <img src="docs/assets/enroll-center.png" alt="指腹中心录入" width="260" /> | <img src="docs/assets/enroll-edges.png" alt="边缘角度录入" width="260" /> | <img src="docs/assets/enroll-complete.png" alt="录入完成" width="260" /> |

<p align="center"><sub>预览图由 <code>--demo-render</code> 合成渲染，仓库内不含任何真实生物特征数据。</sub></p>

---

## 背景

`150×52`（约 7.6 × 2.6 mm）这类窄条电容按压传感器在 Linux 下有三个绕不开的问题：

1. 标准 `libfprint` 的滑动采集方式不适合小面积按压传感器；而 `pre-scan`（`0x40 0x3f`）在 FW `0x0187` 上容易卡住，或返回含义未明的 `0xaf` / `0xcc`。
2. [`filip-rs/libfprint`](https://github.com/filip-rs/libfprint) 的 `elanpress` 驱动通过帧差检测触碰，绕开了 `pre-scan` 稳定性问题；但它在落指 200 ms 后仅取单帧并交给通用 SIFT 匹配，在我们的机器上同指验证 0/7 全部拒识（上游 Issue [#7](https://github.com/filip-rs/libfprint/issues/7)、[#12](https://github.com/filip-rs/libfprint/issues/12) 也有类似反馈）。
3. 传感器高度只有约 2.6 mm，没有覆盖提示时，用户很难靠盲按把指腹和边缘录全。

这个仓库保留 `elanpress` 稳定的无 `pre-scan` USB 传输层，重写了采集、预处理、匹配、模板编解码与引导逻辑，并配套了轻量的 `fprintd` 信号扩展和 GTK4 录入界面。

## 核心实现

| 模块 | 实现要点 |
| --- | --- |
| **采集与预处理** | 开启 LED（`0x40 0x31`）前执行硬件校准（`0x40 0x23` / `0x40 0x24`，卡滞时安全回退）；连拍 14-bit 原始帧（约 40.8 fps），选出运动最小的 5 帧融合（约 3.1 ms/次），再做直流无关的 DoG 带通与局部归一化，可应对全零或不均匀背景。 |
| **2D 混合匹配** | 纯 Rust 标准库 radix-2 2D FFT 频带限制相位相关（BLPOC，覆盖 `±56°` 旋转），结合全分辨率对齐相位、沿脊线/跨脊线峰值唯一性、细节与切向导数、`±1 px` 弹性块一致性与重叠面积置信度。固定阈值 `score > 0.70`，12–17 块模板在 4 线程下约 35–62 ms/次。 |
| **模板格式** | `EPTPL001` 二进制格式：`i8` 量化脊线场 + 1-bit 接触掩码（约 8.8 KB/块，17 块约 150 KB），带 IEEE CRC32 校验，直接存放在标准 `libfprint` `FP3` `FpPrint` 载荷中。 |
| **驱动与服务** | 薄 C 驱动静态链接 `libelanpress_core.a`（零 crates.io 外部依赖，零导出 Rust 符号）。`fprintd-elanpress` 保留全部标准 D-Bus 接口，只为 `elanpress` 设备增加纯信号接口 `io.github.ybze.Elanpress.Enrollment1`，将覆盖、方向和重试原因单播给当前已授权的录入客户端。 |
| **引导界面** | 浅色 GTK4 + Cairo 界面，采用无计数的两阶段引导（先指腹中心，后四向边缘），不再需要手动配置 USB ACL 或导出/导入模板。 |

## 快速开始（Arch Linux）

升级说明、软件包回退方式和开发用直连模式见 [`docs/m4-arch-integration.md`](docs/m4-arch-integration.md) 与 [`packaging/arch/README.zh-CN.md`](packaging/arch/README.zh-CN.md)。

### 1. 构建并安装三个同版本分包

在普通 Arch 终端中（已安装 `base-devel` 与 `git`，**不要在 Nix shell 内执行**）：

```bash
cd packaging/arch
makepkg -si
```

一次 pacman 事务会同时构建并安装三个版本锁定的软件包：

| 软件包 | 作用 |
| --- | --- |
| `libfprint-elanpress-rust` | 替换官方 `libfprint`（仅启用 `elanpress` 驱动） |
| `fprintd-elanpress` | 替换官方 `fprintd`（守护进程、CLI 与 PAM 模块），附带 `Enrollment1` 引导信号 |
| `elanpress-enroll-gui` | GTK4 图形录入工具、桌面入口及旧版 FP3 兼容工具 |

安装前请确认密码登录可用，并仔细核对 pacman 的包替换提示。

### 2. 图形引导录入与测试

```bash
elanpress-enroll-gui
```

选择要录入的手指，点击 **Enroll** 并按提示完成授权。先自然按压指腹中心，再跟随蓝色高亮补齐四个方向边缘；完成后可直接点击 **Test Verify** 测试验证。设备独占、权限检查和模板保存全部由 `fprintd` 完成。

> **之前已经录过指纹？** 选中对应手指后先点 **Test Verify**，旧模板无需迁移。确认 **Replace** 后，`fprintd` 会在新录入开始前删除原有模板，中途取消或失败不会恢复旧指纹。初次测试建议换一根未录入的手指。

也可以用原版 `fprintd` 命令行工具核验（注意使用 `fprintd` 的完整手指名）：

```bash
fprintd-verify -f right-middle-finger
```

录入和验证本身不会改动 PAM。如需将指纹接入系统登录或其他应用认证，请参考对应发行版或软件的文档。

## 系统结构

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

工作区内的辅助工具：
- `crates/elanpress-capture`：独立的 14-bit `libusb` 原始帧探测、采集与检查工具（`EPREC001` 格式，数据严格限制在 `private/`）。
- `crates/elanpress-bench`：离线信号诊断、匹配消融和模板量化评测工具。

## 适用范围与限制

- **已验证机型**：联想小新 Air 14（Arch Linux），ELAN USB `04f3:0c4d`，FW `0x0187`，`150×52`。
- **仅启用单一驱动**：驱动表目前只包含 `04f3:0c4d`（`150×52`），Arch 分包编译 `libfprint` 时只开启 `-Ddrivers=elanpress`，安装期间不启用其他指纹设备驱动。
- **样本规模有限**：离线与实机测试均仅在单人、单台传感器上完成，不是面向大众人群的误识率（FAR）认证。
- **静态模板**：验证通过后的模板在线自学习暂未实现。

## 隔离开发与测试（Nix）

所有编译与自动化测试都可以在 Nix 环境中完成，不安装系统包，也不改动宿主机服务。

### 完整引导录入联测（`.#m5` 环境）

先按 [`packaging/arch/README.zh-CN.md`](packaging/arch/README.zh-CN.md#固定上游源码与离线构建) 准备好 `work/elanpress` 与 `work/fprintd-1.94.5` 两份固定版本源码，再运行：

```bash
# 合成设备端到端测试：虚拟传感器、私有 D-Bus、模拟 Polkit、GTK 与原版 CLI
./scripts/test-m5-nix.sh

# 隔离实机测试：使用真实 USB 传感器与私有总线，模板存放在 private/m5-live/state
./scripts/run-m5-live-nix.sh
./scripts/run-m5-live-nix.sh verify -f right-index-finger
```

合成帧测试用于验证协议与流程联动，不能替代真实手指的识别与安全评测。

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

# 隔离编译 GTK4 GUI 并运行 ASan/UBSan 与无头 PNG 校验
./scripts/build-gui-isolated.sh

# 隔离打包校验（不安装、不使用 sudo）
./scripts/test-m4-packaging.sh   # Nix 暂存校验：库、GUI 与旧版 FP3 往返检查
./scripts/test-m5-packaging.sh   # Arch 宿主工具链：生成并核验三个实际 .pkg.tar.* 分包
```

无硬件时可直接预览引导录入动画：

```bash
./scripts/run-enroll-gui.sh --demo-window
```

## 文档目录

完整索引见 [`docs/README.zh-CN.md`](docs/README.zh-CN.md)。

| 文档 | 说明 |
| --- | --- |
| [`docs/m4-arch-integration.md`](docs/m4-arch-integration.md) | Arch 安装、升级、系统引导录入与回退（English） |
| [`docs/m5-fprintd.md`](docs/m5-fprintd.md) | `Enrollment1` D-Bus 协议、隐私边界与私有总线测试（English） |
| [`packaging/arch/README.zh-CN.md`](packaging/arch/README.zh-CN.md) | 三分包结构、固定源码、手指编号映射与打包测试 |
| [`docs/architecture.md`](docs/architecture.md) | 系统架构与关键设计取舍 |
| [`docs/m3-mosaic.md`](docs/m3-mosaic.md) | 两阶段覆盖录入模型、`EPTPL001` 编解码与 C ABI v2（English） |
| [`docs/m3-driver.md`](docs/m3-driver.md) | `libfprint` 薄 C 驱动、校准顺序与连拍时序（English） |
| [`docs/m3-gui.md`](docs/m3-gui.md) | GTK4 浅色界面布局、配色、状态机与本地存储（English） |
| [`docs/m2-offline.md`](docs/m2-offline.md) | 原始信号分析与离线匹配评测数据（English） |
| [`docs/capture.md`](docs/capture.md) | 14-bit 原始帧采集工具与 `EPREC001` 格式说明（English） |

## 致谢与协议

- USB 硬件通信底座改自 [`filip-rs/libfprint`](https://github.com/filip-rs/libfprint)（Filip Spanne 的 `elanpress` 驱动，提交 `157f5d68`）及上游 [`libfprint`](https://gitlab.freedesktop.org/libfprint/libfprint)。
- 本项目自研代码：**LGPL-2.1-or-later**（见 [`LICENSE`](LICENSE)）。
- [`fprintd`](https://gitlab.freedesktop.org/libfprint/fprintd/-/tree/v1.94.5) 守护进程及 `patches/fprintd-1.94.5-elanpress.patch` 补丁：**GPL-2.0-or-later**。
