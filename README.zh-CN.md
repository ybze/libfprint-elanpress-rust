<div align="center">

![libfprint-elanpress-rust](docs/assets/logo.svg)

# libfprint-elanpress-rust

**面向 Linux 的 ELAN `04f3:0c4d` 按压式指纹方案，附带可视化引导录入。**

[English](README.md) · **简体中文**

[安装](#安装arch-linux) · [录入与验证](#录入与验证) · [适用范围](#适用范围与说明) · [开发文档](docs/development.zh-CN.md) · [文档索引](docs/README.zh-CN.md)

![ELAN 04f3:0c4d](https://img.shields.io/badge/ELAN-04f3%3A0c4d-111827?style=flat-square)
![Arch Linux PKGBUILD](https://img.shields.io/badge/Arch_Linux-PKGBUILD-0067C0?style=flat-square)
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

- **滑动模式反人类** — 在一块小小的平面按键上来回滑动既别扭又容易失败，而且该固件在旧路径下经常卡死。
- **按压驱动识别率低、录入全靠盲猜** — 单帧采集在小面积传感器上很容易把本人手指拒之门外，终端里也没有画面告诉你手指还有哪一块没录上。

**这里把它重新做顺了：**

- **自然轻按，识别更稳** — 专门针对窄条按压传感器重写了采集与匹配，兼容日常轻重按压和手指偏转。
- **可视化引导录入** — 绿色表示已录区域，蓝色提示下一步偏向哪一侧，不显示令人焦躁的次数倒计时。
- **原生走 `fprintd`** — 打开界面点 **Enroll** 就能授权并保存，不用自己改 USB 权限，也不用手动导出导入模板。

## 安装（Arch Linux）

先确认你的设备是否为对应的 ELAN 指纹传感器：

```bash
lsusb | grep -i 04f3:0c4d
```

在普通 Arch 终端中（需已安装 `base-devel` 与 `git`）拉取并安装：

```bash
git clone https://github.com/ybze/libfprint-elanpress-rust.git
cd libfprint-elanpress-rust/packaging/arch
makepkg -si
```

这会在一次 pacman 事务中同时安装三个配套包（`libfprint-elanpress-rust`、`fprintd-elanpress`、`elanpress-enroll-gui`），替换系统原有的 `libfprint` 与 `fprintd`。请确保密码登录正常，并核对 pacman 的包替换提示。

需要升级旧版本或恢复官方包，见 [Arch 安装与回退指南](docs/m4-arch-integration.md) 与 [Arch 打包说明](packaging/arch/README.zh-CN.md)。

## 录入与验证

启动图形引导录入工具：

```bash
elanpress-enroll-gui
```

1. 选择手指，点击 **Enroll**，按提示完成授权。
2. 先自然按压几次指腹中心，再跟着蓝色高亮依次补齐四个方向边缘。
3. 完成后直接点 **Test Verify** 测试，或在终端运行 `fprintd-verify -f right-middle-finger`。

> **之前已经录过指纹？** 选中对应手指后先点 **Test Verify**，旧模板无需迁移。确认 **Replace** 后，`fprintd` 会在新录入开始前删除旧指纹，中途取消无法恢复。初次测试建议先换一根未录入的手指。

安装和录入不会改动 PAM。确认本机验证可靠后，如需接入系统登录或其他应用认证，请参考对应发行版或软件的文档。

## 适用范围与说明

- **已验证硬件**：联想小新 Air 14（Arch Linux），ELAN USB `04f3:0c4d`，FW `0x0187`（`150×52`）。
- **单驱动构建**：当前打包只启用了 `04f3:0c4d`；安装期间其他型号指纹设备不会启用。
- **测试边界**：目前仅在单人单机上完成测试，并非面向大众人群的安全误识率认证。安装后请自行测试异指拒识与休眠唤醒。
- **静态模板**：验证后的模板在线自学习暂未实现。

## 开发与技术文档

系统架构、匹配算法细节、Nix 隔离构建与自动化测试见 [**开发者指南**](docs/development.zh-CN.md) 与 [**文档索引**](docs/README.zh-CN.md)。

## 致谢与协议

- USB 通信底座改自 [`filip-rs/libfprint`](https://github.com/filip-rs/libfprint)（Filip Spanne 的 `elanpress` 驱动）及上游 [`libfprint`](https://gitlab.freedesktop.org/libfprint/libfprint)。
- 本项目自研代码：**LGPL-2.1-or-later**（[`LICENSE`](LICENSE)）。
- `fprintd` 补丁：**GPL-2.0-or-later**。
