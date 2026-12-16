<div align="center">

# Arch Linux 三分包构建说明

[English](README.md) · **简体中文**

</div>

在单次 `pacman` 事务中编译并安装 `libfprint` 驱动、带引导扩展的 `fprintd` 守护进程以及 GTK4 录入前端。

## 编译与安装

在普通 Arch 终端中执行（**不要在 Nix shell 中运行**）：

```bash
cd packaging/arch
makepkg -si
```

该命令会替换系统的 `libfprint` 和 `fprintd`。打包脚本不附带自定义 install hook、服务启停命令、PAM 配置或放宽权限的 Polkit/udev 规则（常规安装期间标准 pacman/systemd hook 仍可能刷新元数据）。安装后请在实际传感器上验证录入、异指拒识与休眠唤醒。

升级流程、系统录入与软件包回退步骤见 [`docs/m4-arch-integration.md`](../../docs/m4-arch-integration.md)。

## 分包结构与升级说明

三个分包共用同一套包集版本号 **`1.94.10.r2-1`**。Arch 分包要求共享 `pkgver`/`pkgrel`，因此 `1.94.10.r2` 不代表上游 `fprintd` 版本为 1.94.10 —— 其源码与 `provides` 仍为 `1.94.5`。

| 软件包 | 包含内容 | 依赖与替代关系 |
| --- | --- | --- |
| `libfprint-elanpress-rust` | 链接 Rust 核心的 `libfprint`（仅启用 `elanpress`）、头文件、`pkg-config`、autosuspend `hwdb` | 提供 `libfprint=1.94.100`、`libfprint-2.so=2-64`；与 `libfprint` 冲突 |
| `fprintd-elanpress` | 打过引导补丁的 `fprintd` 1.94.5、命令行工具、`pam_fprintd.so`、systemd/D-Bus/Polkit 文件、翻译与手册页 | 提供 `fprintd=1.94.5`；与 `fprintd` 冲突；严格依赖同版本 `libfprint-elanpress-rust` 及 SONAME |
| `elanpress-enroll-gui` | GTK4 图形录入前端、桌面入口（`Exec=elanpress-enroll-gui`）、旧版 `elanpress-fp3-validate` 与 `elanpress-fprintd-import` | 严格依赖同版本的 `libfprint-elanpress-rust` 与 `fprintd-elanpress` |

**从单包旧版 `1.94.10.r1-1` 升级**：
- `r2` 沿用 `libfprint-elanpress-rust` 包名升级旧驱动包，原先打包在其中的 `/usr/bin/elanpress-*` 已拆分到 `elanpress-enroll-gui`。
- 必须**同时安装/升级三个包**（`makepkg -si` 会一次提交给 pacman），由 pacman 在事务内直接转移文件归属。
- 不要将 `elanpress-enroll-gui` 与旧版 `r1` 混装，也不要手动删文件或强行覆盖。若只升级驱动包，旧版 GUI 文件会被移除而不会安装替代包。
- `PKGBUILD` 中的 `provides=('libfprint=1.94.100' 'libfprint-2.so')` 用于延续 `v0.1.0`（`1.94.10.r1-1`）的版本兼容；`makepkg` 会根据最终 ELF64 SONAME 自动推导 `libfprint-2.so=2-64`。

## 固定上游源码与离线构建

`PKGBUILD` 依赖当前完整仓库目录，不能单独抽出来构建。`ELANPRESS_REPO_ROOT` 默认指向 `packaging/arch/../..`，若将配方复制到别处需显式设置该变量。

| 上游仓库 | 固定提交 | 本地目录行为 |
| --- | --- | --- |
| [`filip-rs/libfprint`](https://github.com/filip-rs/libfprint)（`1.94.10`） | `157f5d68a5a9abe610a0841165fcd814ba4c3b3d` | 存在 `work/elanpress` 时要求 HEAD 精确匹配，否则按提交号拉取 |
| [`freedesktop/fprintd`](https://gitlab.freedesktop.org/libfprint/fprintd)（`v1.94.5`） | `b54a007ccf58ac0ae074c7151b223f35cbd17306` | 存在 `work/fprintd-1.94.5` 时直接用 `git archive` 读取该提交对象（缺失即报错，不静默联网回退）；否则按提交号拉取 |

构建边界：
- 两份本地上游源码保持只读；所有补丁仅作用于 `$srcdir` 中的干净归档（`patches/fprintd-1.94.5-elanpress.patch`、`driver/elanpress/meson-integration.patch`、`staging-build.patch`）。
- 仅复制 `Cargo.toml`、`Cargo.lock`、`crates/`、`driver/`、`tools/` 到 `$srcdir/workspace`，绝不带入 `private/`、`work/` 或 `target/`。
- Cargo 以 `--offline --locked` 编译，零 crates.io 外部依赖。
- `fprintd` 通过重定位后的私有 `.pc` 文件链接本次新编的 `libfprint`，不链接宿主已安装版本。
- `elanpress-enroll-gui` 以 `ELANPRESS_INSTALLED_BUILD=1` 编入 `fprintd_client.c`。Arch 产出的 ELF 文件无任何 RPATH/RUNPATH。**切勿将 Nix 暂存测试产物安装到 Arch 宿主机**（其中可能保留 `/nix/store` rpath）。

## 安装路径与权限边界

- `/usr/lib/fprintd`、`/usr/bin/fprintd-{enroll,verify,list,delete}`
- `/usr/lib/security/pam_fprintd.so`（不修改 `/etc/pam.d`）
- `/usr/lib/systemd/system/fprintd.service`（保持上游沙箱配置、`StateDirectory=fprint`、`StateDirectoryMode=0700`）
- `/usr/share/dbus-1/{system-services,system.d,interfaces}/`（保留原有激活与策略，仅增加 `io.github.ybze.Elanpress.Enrollment1` 接口声明）
- `/usr/share/polkit-1/actions/net.reactivated.fprint.device.policy`（沿用上游默认策略，不放宽授权）
- `/etc/fprintd.conf`（已列入 `backup`，升级时保留本地修改）
- `/usr/share/applications/elanpress-enroll-gui.desktop`

## 旧版 FP3 工具与手指编号映射

日常录入默认走 `fprintd` 系统总线。直连本地存储和 FP3 导出/导入工具仅作为开发与兼容工具保留：

- `elanpress-enroll-gui --export-fp3` / `--validate-fp3` 与 `elanpress-fp3-validate` 均无头运行，严格校验驱动、设备、手指编号与序列化逐字节往返一致性。
- 安装版的本地测试字典位于 `${XDG_DATA_HOME:-$HOME/.local/share}/elanpress-enroll-gui/`（仓库内运行则限制在 `private/`），目录 `0700`、单硬链接常规文件 `0600`；GUI 拒绝以 root 运行。
- `elanpress-fprintd-import --user USER --finger NAME --fp3 FILE [--state-dir DIR] [--dry-run]`：
  - 指定自定义 `--state-dir` 时仅允许普通用户离线执行，不调用 `systemctl` 或 `getent`。
  - 默认写入 `/var/lib/fprint` 时需 root 权限，会在原子写入前停止正在运行的 `fprintd` 且不主动重启（下次 D-Bus 调用自动拉起）。
  - `--dry-run` 不写入任何文件。如异常中断留下 `.elanpress-import.lock`，需人工检查；勿并发运行导入工具。

### 手指编号映射

`fprintd` 将模板保存在 `/var/lib/fprint/<user>/elanpress/0/<hex>`。注意 GUI / 导入工具参数省略了 `-finger` 后缀（拇指除外），而 `fprintd-verify` / `fprintd-enroll` 使用完整名：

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

## 隔离打包验证

在仓库根目录以普通用户执行（无需 `sudo`，不安装系统包，不访问宿主机总线或 USB 硬件）：

```bash
./scripts/test-m4-packaging.sh   # 离线 Nix：校验 libfprint、GUI 与 FP3 桥接工具
./scripts/test-m5-packaging.sh   # Arch 宿主工具链：构建并审计全部 3 个 .pkg.tar.* 归档
```

两份脚本仅写入 `target/m5-packaging/`，不改动 `packaging/arch/{src,pkg,*.pkg.tar.*}`，将总线地址指向不存在的 socket，并核对本地上游源码未被修改。

| 脚本 | 运行环境 | 检查范围 | 产物路径 |
| --- | --- | --- | --- |
| `test-m4-packaging.sh` | 离线 Nix | Rust 测试、`libfprint` 单元测试、`-Werror` 编译、ELF/SONAME/符号洁净度、无头 PNG 调色板、XDG 存储安全守卫、合成 FP3 往返与反例守卫（不编译 `fprintd`） | `target/m5-packaging/m4-stage/verification.log` |
| `test-m5-packaging.sh` | Arch 宿主（已装 `base-devel`、`PKGBUILD` 的 `makedepends`、`python`、`desktop-file-utils`、`libarchive`、`binutils`） | 完整 `makepkg`（不带 `-s`/`-i`）、`check()`、fakeroot、恰好产出 3 个分包（`!debug`）、`.PKGINFO` 版本/provides/SONAME 依赖、文件归属互斥、systemd/D-Bus/Polkit 权限、链接解析、零 RPATH、desktop/PNG 校验 | `target/m5-packaging/arch-stage/{verification.log,packages/}` |

两项测试均不执行真实 `pacman` 安装事务，也不覆盖实时 Polkit/PAM 授权、物理采集或休眠唤醒。
