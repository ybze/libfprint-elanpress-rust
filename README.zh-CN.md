<div align="center">

![libfprint-elanpress-rust](docs/assets/logo.svg)

# libfprint-elanpress-rust

**面向 Linux 的 ELAN `04f3:0c4d` 按压式指纹方案，附带可视化引导录入。**

[English](README.md) · **简体中文**

[安装](#安装) · [录入与验证](#录入与验证) · [适用范围](#适用范围与说明) · [开发文档](docs/development.zh-CN.md) · [文档索引](docs/README.zh-CN.md)

![ELAN 04f3:0c4d](https://img.shields.io/badge/ELAN-04f3%3A0c4d-111827?style=flat-square)
[![Linux 安装](https://img.shields.io/badge/Linux-Installation-0067C0?style=flat-square)](#安装)
![License](https://img.shields.io/badge/License-LGPL--2.1%20%2F%20GPL--2.0-16A34A?style=flat-square)

</div>

| 1. 录入中心 | 2. 补齐边缘 | 3. 完成保存 |
| :---: | :---: | :---: |
| ![录入中心](docs/assets/enroll-center.png) | ![补齐边缘](docs/assets/enroll-edges.png) | ![完成保存](docs/assets/enroll-complete.png) |
| 自然按压指腹中心 | 跟着蓝色高亮补齐四边角度 | 直接保存到系统 `fprintd` |

*预览图由 `--demo-render` 合成渲染，仓库内不含任何真实生物特征数据。*

---

## 为什么做这个项目

联想小新 Air 14 等轻薄本配的是一块很小的窄条电容指纹键（ELAN `04f3:0c4d`）。在 Linux 下，现有驱动用起来往往很不顺手：

- **滑动模式反人类** — 在小小的平面按键上来回滑动既别扭，识别也容易失败。
- **通用按压驱动在小面积传感器上表现不稳** — 单帧采集容易拒识本人手指，终端录入也看不到手指还有哪一侧没有覆盖。

**这里把它重新做顺了：**

- **自然轻按，识别更稳** — 针对窄条按压传感器定制的采集与匹配引擎，兼容日常轻重按压与手指偏转。
- **可视化引导录入** — 绿色标记已录入区域，蓝色提示下一步按压边缘，跟着画面补齐整个指腹即可。
- **原生接入 `fprintd`** — 选择手指点击 **Enroll**，按系统提示授权后直接保存到 `fprintd`。

## 安装

先确认指纹传感器的 USB ID：

```bash
lsusb -d 04f3:0c4d
```

如果没有输出，请先核对设备型号。安装会切换整台机器的指纹服务，请保留密码登录，并在切换前结束正在进行的指纹操作。

展开对应发行版的步骤。Arch Linux 已完成实机录入测试；NixOS 和通用源码安装目前只做过隔离构建验证。

<details open>
<summary><strong>Arch Linux</strong> · 使用 makepkg 安装</summary>

在普通用户的终端中运行：

```bash
sudo pacman -S --needed base-devel git
git clone https://github.com/ybze/libfprint-elanpress-rust.git
cd libfprint-elanpress-rust/packaging/arch
makepkg -si
```

`makepkg -si` 会构建驱动、`fprintd` 服务和图形录入工具。确认 `pacman` 提示替换的是 `libfprint` 和 `fprintd`，并一次安装全部三个包。

如果升级前已有 `fprintd` 在运行，请关闭指纹应用，等旧服务空闲退出后再打开录入工具。

[软件包说明](packaging/arch/README.zh-CN.md) · [升级与回退](docs/m4-arch-integration.md)

</details>

<details>
<summary><strong>NixOS</strong> · 导入 NixOS 模块</summary>

**1. 添加 Flake 输入。** 在系统的 `flake.nix` 中加入：

```nix
inputs.elanpress.url = "github:ybze/libfprint-elanpress-rust";
```

**2. 启用模块。** 把 `elanpress` 加入 `outputs` 参数，再把下面的模块和开关加入现有主机的 `modules` 列表。以主机 `laptop` 为例：

```nix
outputs = { nixpkgs, elanpress, ... }: {
  nixosConfigurations.laptop = nixpkgs.lib.nixosSystem {
    modules = [
      ./configuration.nix
      elanpress.nixosModules.default
      { services.elanpress.enable = true; }
    ];
  };
};
```

如果已设置 `services.fprintd.package`，请移除冲突的配置，并关闭 TOD。仅录入和验证指纹时，只需打开 `services.elanpress.enable`。

**3. 构建并切换系统。** 在系统配置目录执行，将 `laptop` 换成你的配置名：

```bash
sudo nixos-rebuild build --flake .#laptop
sudo nixos-rebuild switch --flake .#laptop
```

[不用 Flakes 的安装方式与系统回退](docs/installation.zh-CN.md#nixos)

</details>

<details>
<summary><strong>Debian、Ubuntu、Fedora 及其他 systemd 发行版</strong> · 从源码安装</summary>

保留发行版的 `fprintd` 软件包和命令行工具，通过 systemd 让服务从 `/opt/elanpress` 启动。该目录下的程序需要自行更新。

**1. 安装依赖。** 按发行版选择一条命令。

Debian 13、Ubuntu 24.04 及更新版本：

```bash
sudo apt install --no-install-recommends fprintd polkitd git build-essential meson \
  ninja-build pkg-config patch patchelf gettext python3 \
  libglib2.0-dev libgusb-dev libgtk-4-dev libpolkit-gobject-1-dev
```

Fedora：

```bash
sudo dnf install fprintd polkit git gcc gcc-c++ meson ninja-build \
  pkgconf-pkg-config patch patchelf gettext python3 glib2-devel \
  libgusb-devel gtk4-devel polkit-devel
```

**2. 检查编译环境和服务。** 需要 Rust 1.88 或更高版本、配套的 Cargo 和 GTK 4.12 或更高版本。可通过 [rustup](https://rustup.rs/) 安装 Rust 稳定版。

```bash
rustc --version
cargo --version
pkg-config --modversion gtk4
systemctl cat fprintd.service
grep '^SystemdService=' /usr/share/dbus-1/system-services/net.reactivated.Fprint.service
```

确认服务中有 `BusName=net.reactivated.Fprint`，最后一条命令输出 `SystemdService=fprintd.service`。如果已有自定义启动命令，或安全策略禁止从 `/opt` 启动程序，请先停在这里。不要关闭 SELinux 或 AppArmor。

**3. 构建。** 在发行版自带的环境中以普通用户运行：

```bash
git clone https://github.com/ybze/libfprint-elanpress-rust.git
cd libfprint-elanpress-rust
stage=$(./packaging/linux/build.sh) && printf '%s\n' "$stage"
```

**4. 安装并切换服务。** 构建成功后会打印暂存目录。留在同一终端，确认目标路径没有其他安装占用，再执行以下首次安装命令：

```bash
(
  set -eu
  test -x "${stage:?}/libexec/fprintd"
  test ! -e /etc/systemd/system/fprintd.service.d/elanpress.conf
  sudo mkdir -p /opt /usr/local/bin
  sudo mkdir -m755 /opt/elanpress
  sudo install -Dm755 "$stage/lib/libfprint-2.so.2" /opt/elanpress/lib/libfprint-2.so.2
  sudo install -Dm755 "$stage/libexec/fprintd" /opt/elanpress/libexec/fprintd
  sudo install -Dm755 "$stage/bin/elanpress-enroll-gui" /opt/elanpress/bin/elanpress-enroll-gui
  sudo ln -s /opt/elanpress/bin/elanpress-enroll-gui /usr/local/bin/elanpress-enroll-gui
  sudo install -Dm644 packaging/linux/elanpress.conf /etc/systemd/system/fprintd.service.d/elanpress.conf
  sudo systemctl daemon-reload
  sudo systemctl try-restart fprintd.service
)
```

运行 `systemctl show -p ExecStart fprintd.service`，确认启动路径为 `/opt/elanpress/libexec/fprintd`。

[更新与回退](docs/installation.zh-CN.md#回退与更新)

</details>

### 检查安装

以普通用户运行：

```bash
fprintd-list "$USER"
```

如果列出了 ELAN 设备，就可以开始录入。首次使用时显示 `has no fingers enrolled` 是正常的。若显示 `No devices available`，请核对 USB ID，并用 `journalctl -u fprintd.service -b` 查看服务日志。

## 录入与验证

启动图形引导录入工具：

```bash
elanpress-enroll-gui
```

1. 选择手指，点击 **Enroll**，按提示完成授权。
2. 先自然按压几次指腹中心，再跟着蓝色高亮依次补齐四个方向边缘。
3. 完成后直接点 **Test Verify** 测试，或在终端运行 `fprintd-verify -f right-middle-finger`。

> **已有指纹时注意**：建议先点 **Test Verify** 测试，或换一根未录入的手指尝试。确认 **Replace** 后，`fprintd` 会在新录入完成前删除原有指纹，中途取消无法恢复。

如需在系统登录或应用中使用指纹，请先确认本机验证可靠，再参考发行版或应用的认证配置文档。

## 适用范围与说明

- **已验证硬件**：联想小新 Air 14（Arch Linux），ELAN USB `04f3:0c4d`，FW `0x0187`（`150×52`）。
- **硬件支持**：本项目的服务只支持 `04f3:0c4d`。启用后，其他型号的指纹设备无法通过 `fprintd` 使用。
- **测试边界**：目前仅在单人单机上完成测试，并非面向大众人群的安全误识率认证。安装后请自行测试异指拒识与休眠唤醒。
- **静态模板**：指纹录入后保持静态，暂不支持验证后在线自学习。

## 开发与技术文档

系统架构、匹配算法细节、Nix 隔离构建与自动化测试见 [**开发者指南**](docs/development.zh-CN.md) 与 [**文档索引**](docs/README.zh-CN.md)。

## 致谢与协议

- USB 通信底座改自 [`filip-rs/libfprint`](https://github.com/filip-rs/libfprint)（Filip Spanne 的 `elanpress` 驱动）及上游 [`libfprint`](https://gitlab.freedesktop.org/libfprint/libfprint)。
- 本项目自研代码：**LGPL-2.1-or-later**（[`LICENSE`](LICENSE)）。
- `fprintd` 补丁：**GPL-2.0-or-later**。
