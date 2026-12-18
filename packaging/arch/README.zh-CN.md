<div align="center">

![libfprint-elanpress-rust](../../docs/assets/logo.svg)

# Arch Linux 分包构建

**包含 `libfprint` 驱动、引导版 `fprintd` 服务与 GTK4 录入界面的本地 `PKGBUILD`。**

[English](README.md) · **简体中文**

</div>

## 编译与安装

安装 `base-devel` 和 `git` 后，在普通 Arch 终端中执行：

```bash
git clone https://github.com/ybze/libfprint-elanpress-rust.git
cd libfprint-elanpress-rust/packaging/arch
makepkg -si
```

该命令会在一次 `pacman` 事务中编译并安装三个配套包，替换系统原有的 `libfprint` 与 `fprintd`。软件包不会改动 PAM 或系统授权规则。

引导录入、升级注意事项与软件包回退步骤见 [`docs/m4-arch-integration.md`](../../docs/m4-arch-integration.md)。

## 分包列表与升级

三个分包共用同一套版本号 **`1.94.10.r2-1`**（`fprintd` 上游源码与 `provides` 仍为 `1.94.5`）。

| 软件包 | 包含内容 | 替代与依赖关系 |
| --- | --- | --- |
| `libfprint-elanpress-rust` | 仅启用 `elanpress` 驱动的 `libfprint`、头文件、`pkg-config`、autosuspend `hwdb` | 提供 `libfprint=1.94.100`、`libfprint-2.so=2-64`；与 `libfprint` 冲突 |
| `fprintd-elanpress` | 带引导扩展的 `fprintd` 1.94.5、命令行工具、`pam_fprintd.so`、systemd/D-Bus/Polkit 文件与手册页 | 提供 `fprintd=1.94.5`；与 `fprintd` 冲突；严格依赖同版本 `libfprint-elanpress-rust` |
| `elanpress-enroll-gui` | GTK4 录入界面、桌面入口、可选的 `elanpress-fp3-validate` 与 `elanpress-fprintd-import` 命令行工具 | 严格依赖上述两个同版本软件包 |

**从 `v0.1.0`（`1.94.10.r1-1`）升级**：
- 必须同时安装/升级全部三个包（`makepkg -si` 会自动合并到同一次事务），以便 `pacman` 平滑转移 `/usr/bin/elanpress-*` 的文件归属。
- 不要将 `elanpress-enroll-gui` 与旧版 `r1` 混装，也不要手动删文件或强制覆盖。
- `/var/lib/fprint` 下已有指纹模板无需迁移。

### 手指编号映射

`fprintd` 将模板保存在 `/var/lib/fprint/<user>/elanpress/0/<hex>`。GUI 和导入工具参数省略 `-finger`（拇指除外），而原版 `fprintd` 命令行工具需要完整名称：

| GUI / 导入工具 `--finger` | `fprintd` 命令行名称 | 存储文件名（hex） |
| --- | --- | --- |
| `left-thumb` | `left-thumb` | `1` |
| `left-index` | `left-index-finger` | `2` |
| `left-middle` | `left-middle-finger` | `3` |
| `left-ring` | `left-ring-finger` | `4` |
| `left-little` | `left-little-finger` | `5` |
| `right-thumb` | `right-thumb` | `6` |
| `right-index` | `right-index-finger` | `7` |
| `right-middle` | `right-middle-finger` | `8` |
| `right-ring` | `right-ring-finger` | `9` |
| `right-little` | `right-little-finger` | `a` |

---

## 固定上游源码与离线构建

`PKGBUILD` 依赖当前完整仓库目录（`ELANPRESS_REPO_ROOT` 默认指向 `packaging/arch/../..`）。

| 上游仓库 | 固定提交 | 本地目录行为 |
| --- | --- | --- |
| [`filip-rs/libfprint`](https://github.com/filip-rs/libfprint)（`1.94.10`） | `157f5d68a5a9abe610a0841165fcd814ba4c3b3d` | 存在 `work/elanpress` 时要求 HEAD 精确匹配，否则按提交号拉取 |
| [`freedesktop/fprintd`](https://gitlab.freedesktop.org/libfprint/fprintd)（`v1.94.5`） | `b54a007ccf58ac0ae074c7151b223f35cbd17306` | 存在 `work/fprintd-1.94.5` 时直接归档该提交对象（缺失即报错，不静默联网回退）；否则按提交号拉取 |

构建规则：
- 本地两份上游源码目录保持只读，补丁仅作用于 `$srcdir` 中的干净归档。
- 仅复制 `Cargo.toml`、`Cargo.lock`、`crates/`、`driver/`、`tools/` 到 `$srcdir/workspace`，绝不带入 `private/`、`work/` 或 `target/`。
- Cargo 以 `--offline --locked` 编译，零 crates.io 外部依赖。
- `fprintd` 通过重定位后的 `.pc` 文件链接本次新编的 `libfprint`，不链接宿主机已有库。
- `PKGBUILD` 保留 `provides=('libfprint=1.94.100' 'libfprint-2.so')` 以延续 `v0.1.0` 的版本兼容，`makepkg` 会根据 ELF64 SONAME 自动推导 `libfprint-2.so=2-64`。
- Arch 产出的 ELF 文件无任何 RPATH/RUNPATH。**切勿将 Nix 暂存测试产物安装到 Arch 宿主机。**

## 安装路径与独立 FP3 工具

系统安装路径：
- `/usr/lib/fprintd`、`/usr/bin/fprintd-{enroll,verify,list,delete}`、`/usr/lib/security/pam_fprintd.so`
- `/usr/lib/systemd/system/fprintd.service`（上游沙箱、`StateDirectory=fprint`、`StateDirectoryMode=0700`）
- `/usr/share/dbus-1/{system-services,system.d,interfaces}/`（原版文件 + `io.github.ybze.Elanpress.Enrollment1`）
- `/usr/share/polkit-1/actions/net.reactivated.fprint.device.policy`（沿用上游默认策略）
- `/etc/fprintd.conf`（列入 `backup`，升级时保留本地修改）
- `/usr/share/applications/elanpress-enroll-gui.desktop`

可选的独立 FP3 命令行工具（用于离线校验或手动导入；日常录入请直接使用 `elanpress-enroll-gui` 经 `fprintd` 保存）：
- `elanpress-enroll-gui --export-fp3` / `--validate-fp3` 与 `elanpress-fp3-validate` 无头运行，严格校验驱动、设备、手指与序列化逐字节往返一致性。
- 直连模式的本地模板文件位于 `${XDG_DATA_HOME:-$HOME/.local/share}/elanpress-enroll-gui/`（目录 `0700`、单硬链接文件 `0600`），GUI 拒绝以 root 运行。
- `elanpress-fprintd-import --user USER --finger NAME --fp3 FILE [--state-dir DIR] [--dry-run]` 写入 `/var/lib/fprint` 前会先停止正在运行的 `fprintd`（需 root）；指定 `--state-dir` 时仅允许普通用户离线运行。

## 隔离打包验证

在仓库根目录以普通用户执行（无需 `sudo`，不安装系统包，不访问宿主机总线或 USB 硬件）：

```bash
./scripts/test-m4-packaging.sh   # 离线 Nix：校验 libfprint、GUI 与 FP3 往返检查
./scripts/test-m5-packaging.sh   # Arch 宿主工具链：构建并审计全部 3 个 .pkg.tar.* 归档
```

| 脚本 | 运行环境 | 检查范围 | 产物路径 |
| --- | --- | --- | --- |
| `test-m4-packaging.sh` | 离线 Nix | Rust 测试、`libfprint` 单元测试、`-Werror` 编译、ELF/SONAME/符号洁净度、无头 PNG 调色板、XDG 存储守卫、合成 FP3 往返（不编译 `fprintd`） | `target/m5-packaging/m4-stage/verification.log` |
| `test-m5-packaging.sh` | Arch 宿主（`base-devel`、`PKGBUILD` 的 `makedepends`、`python`、`desktop-file-utils`、`libarchive`、`binutils`） | 完整 `makepkg`（不带 `-s`/`-i`）、`check()`、fakeroot、恰好 3 个分包（`!debug`）、`.PKGINFO` 版本/SONAME 依赖、文件归属互斥、systemd/D-Bus/Polkit 权限、链接解析、零 RPATH、desktop/PNG 校验 | `target/m5-packaging/arch-stage/{verification.log,packages/}` |

两项测试均不执行真实 `pacman` 安装事务，也不覆盖实时 Polkit/PAM 授权、物理采集或休眠唤醒。
