# NixOS 与其他 Linux 发行版

[English](installation.md) · **简体中文** · [Arch Linux 安装](../packaging/arch/README.zh-CN.md)

先用 `lsusb -d 04f3:0c4d` 确认型号。以下两种方式都会改变**所有用户**使用的指纹服务，其他型号的指纹设备将无法通过 `fprintd` 使用。请保留密码登录，等所有指纹操作结束后再切换服务。

实机录入测试在 Arch Linux 上完成。以下安装方式经过隔离构建检查，尚未在各发行版上实机验收。

## NixOS

在系统的 `flake.nix` 中添加输入：

```nix
inputs.elanpress.url = "github:ybze/libfprint-elanpress-rust";
```

在 `outputs` 的参数中加入 `elanpress`，把模块和开关加入现有主机的 `modules` 列表。例如：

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

模块使用系统的 `pkgs` 构建驱动、服务和录入工具，启用 Polkit。请移除冲突的 `services.fprintd.package` 设置并关闭 TOD。仅为录入指纹，设置 `services.elanpress.enable` 即可。在 NixOS 26.05 上，另行设置 `services.fprintd.enable = true` 也会默认启用指纹 PAM 认证。

在系统配置目录运行，把 `laptop` 换成你的主机名：

```bash
sudo nixos-rebuild build --flake .#laptop
sudo nixos-rebuild switch --flake .#laptop
```

**不用 Flake？** 将本项目完整克隆到 `configuration.nix` 旁的 `libfprint-elanpress-rust/`，在现有 `imports` 中加入 `./libfprint-elanpress-rust/packaging/nix/module.nix`，设置 `services.elanpress.enable = true;`，然后运行 `sudo nixos-rebuild switch`。

安装后前往[录入与验证](../README.zh-CN.md#录入与验证)。**回退**时移除模块和开关，恢复原有配置并重新构建；也可在启动时选择上一代系统。回退系统不会删除已录入的指纹。

## 其他 Linux 发行版

适用于使用 systemd、Polkit 和发行版 `fprintd` 的桌面系统。这里用一个 [systemd 配置片段](../packaging/linux/elanpress.conf) 指定服务程序，保留发行版的命令行工具、授权策略和系统库。`/opt/elanpress` 下的程序需要自行更新。

### 准备依赖

Debian 13、Ubuntu 24.04 及更新版本：

```bash
sudo apt install --no-install-recommends fprintd polkitd git build-essential meson ninja-build pkg-config patch patchelf gettext python3 libglib2.0-dev libgusb-dev libgtk-4-dev libpolkit-gobject-1-dev
```

Fedora：

```bash
sudo dnf install fprintd polkit git gcc gcc-c++ meson ninja-build pkgconf-pkg-config patch patchelf gettext python3 glib2-devel libgusb-devel gtk4-devel polkit-devel
```

还需要 **Rust 1.88 或更高版本**及配套的 Cargo。发行版自带版本较早时，可用 [rustup](https://rustup.rs/) 安装稳定版。检查工具链与服务：

```bash
rustc --version
cargo --version
pkg-config --modversion gtk4
systemctl cat fprintd.service
```

GTK 至少需要 4.12。请确认 `fprintd.service` 使用 `BusName=net.reactivated.Fprint`，且 D-Bus 激活文件（通常为 `/usr/share/dbus-1/system-services/net.reactivated.Fprint.service`）包含 `SystemdService=fprintd.service`。如果系统使用其他服务、已有自定义启动命令，或安全策略不允许从 `/opt` 启动，请勿套用以下步骤。不要为此关闭 SELinux 或 AppArmor。

### 构建与安装

在发行版自带的终端中，以普通用户运行。脚本会获取固定版本的上游源码，构建后检查动态链接并渲染一张模拟录入图。

```bash
git clone https://github.com/ybze/libfprint-elanpress-rust.git
cd libfprint-elanpress-rust
stage=$(./packaging/linux/build.sh) && printf '%s\n' "$stage"
```

构建成功后，在同一终端执行。以下命令用于首次安装；如目标路径已存在，请先核实归属，不要覆盖其他程序。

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

用 `systemctl show -p ExecStart fprintd.service` 确认启动路径为 `/opt/elanpress/libexec/fprintd`，然后以普通用户[录入与验证](../README.zh-CN.md#录入与验证)。若启动失败，查看 `journalctl -u fprintd.service -b`，按下方步骤恢复发行版服务。

### 回退与更新

关闭录入工具，确认没有正在进行的验证。只移除本次安装的文件，保留 `/var/lib/fprint`。更新时可先构建新版，再回退并重新安装。

```bash
sudo rm /etc/systemd/system/fprintd.service.d/elanpress.conf
sudo systemctl daemon-reload
sudo systemctl try-restart fprintd.service
sudo rm /usr/local/bin/elanpress-enroll-gui
sudo rm /opt/elanpress/{bin/elanpress-enroll-gui,libexec/fprintd,lib/libfprint-2.so.2}
sudo rmdir /opt/elanpress/{bin,libexec,lib} /opt/elanpress
```
