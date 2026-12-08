# ELAN 按压识别：MR !530 独立测试

> 此预扫描修补路线已停止，本文仅保留旧实验查证。最新旧路径遇未明0xcc；现成elanpress已明确支持同ID/FW，当前验证见[elanpress-test.md](elanpress-test.md)。不要继续按本文重录；新驱动须显式带`--backend elanpress`。

## 当前结论

- 本机 USB `04f3:0c4d`，USB 描述符 `bcdDevice 1.87`；现已通过设备协议另外读取 FW 为 `0x0187`、尺寸 `150×52`。
- 源码：<https://gitlab.freedesktop.org/libfprint/libfprint/-/merge_requests/530>，固定提交 `bc986621b906546836cb008355c1e8d5cd88a0db`。
- `libfprint/drivers/elan.h` 含 `0c4d`，没有 bcdDevice 限制；不等于协议已经过本机验证。
- `elan.c` 设置 `FP_SCAN_TYPE_PRESS`、15 个录入阶段、SIGFM、阈值 24。
- **原 MR 仍用 7–30 帧、末尾丢 2 帧、裁高 50、运动估计和拼接。** SIGFM 不等于真正单帧按压流程，匹配可靠性仍未验证。
- 两次用户失败暴露不同问题：`enroll-20261208-155623.log` 已过2阶段、第二次满30帧提前报告finger-off后背景7657/delta4419，疑手指背景污染；`enroll-20261208-161103.log` 则在首次校准背景均值2、delta2888，状态0x01一直持续到约0.46秒预算耗尽。后者发生在采集前，不能用于验证满帧修复。
- 已修复共同采集路径：满30帧只限制保存数量，继续读取并丢弃新帧，直到 pre-scan 超时表示手指离开，再提交图像、停止和进入下一轮；取消与真实 USB/未知状态错误仍走原有失败路径。不放宽校准/匹配阈值，不增加固件命令。持续按住会等待抬手或取消，不再自动开始下一轮。
- 实机空载对照：普通校准可直接通过，说明间歇性；临时把 CHECK_NEEDED 改为 `elan_need_calibration(self) || self->calib_status != 0x03` 强制走一次固件校准循环。默认10次预算4次测试中2次失败；仅0c4d/0187增加到60次预算后4/4完成，0x01→0x03耗时1.600、1.342、1.135、2.940秒，随后新背景delta43–44通过。证据日志 `private/calibration-forced-{short,long}*.log`。这是小样本、顺序测试，不是统计可靠性保证。
- 当前正式代码已撤掉强制校准逻辑；仅0c4d/0187预算增至100次（约5秒轮询，单次USB等待另计），保留0x01→0x03和新背景检查，加入明确的校准中/完成提示；其他设备保持原预算。最终普通空载探测通过，进入采集即取消，没有录入指纹；退出码1是预期取消，不是校准失败。
- 最新 `private/press-once-probe-20261208-165334.log` 在打开设备时报Access denied：USB节点已变为003/005，新节点无用户ACL，未进入校准或采集。probe现动态检查当前节点及读写权限，缺权限时给出单节点setfacl命令，并在开设备/创建日志前退出；实测通过，未改驱动。
- 最近有效采集 `private/press-once-probe-20261208-165045.log` 通过stage1：71次pre-scan均为55，满30帧后继续41次排空读取，到正常等待超时才提交图像。实机验证满帧不提前报抬手；末尾取消为脚本预期行为，无完整模板。此次无af，中途af仍未实测。
- af依据仍来自162457日志：初始af27次后恢复55、20帧后再af使旧版退出；这不等于af必是抬手。当前最佳完整录入尝试仍9/15。
- 仅0c4d/0187：初始无帧af仍限100次延迟重试；中途af则冻结已有帧，继续排空后续0x55的图像但不追加，等待原有pre-scan超时才结束本轮。歧义区间从首次中途af起总限3秒，af/55不延长它；USB等待裁到剩余预算，预算耗尽的超时不冒充抬手。持续歧义仍失败，取消和未知码仍传播；少于7帧遇正常抬手超时仍要求重试，不放宽匹配或校准阈值。
- 补丁顺序：prescan-debug → wait-finger-off → 0187-calibration-budget → 0187-initial-af-retry → 0187-mid-af-drain（均在patches/、带mr530-elan-前缀）。五份可精确重建源码。编译、Meson4通过/34跳过、SIGFM8case/24assertions通过。桩回归编译实际capture_run_state/capture_complete并模拟27af→20帧→af序列，覆盖恢复55不混帧、抬手超时、太少帧、总时限、裁短超时和取消；旧版在新断言失败。不是完整USB回放；单次普通路径实机通过，中途af分支、完整15阶段和匹配未验证。
- 包装脚本用 stdbuf 行缓冲显示提问，首次选 n；后台等待保留终端 stdin，Ctrl+C 先请求库取消，3 秒未退出则终止测试进程。模拟程序验证过提示可见、stdin、退出码和阻塞输入时 3 秒取消。
- `fp_print_equal` 未处理 SIGFM 的编译警告尚在，暂不扩展修复；后续接入 fprintd 前需核查影响。

## 本地布局

- `work/libfprint/`：固定提交加五份补丁；`build/`仅启用elan。重建后用 `git -C work/libfprint apply ../../patches/<文件名>` 按上述顺序应用对应的 `mr530-elan-*.patch`（不要按文件名排序）。
- `work/packages/`、`work/deps/`：从当前 Arch 镜像下载并解包的 libgusb 0.4.9-2 / doctest 2.5.3-1，未安装到系统。解包后的两份 pkg-config 文件 prefix 已改为本地绝对路径。
- `scripts/fingerprint-test.sh`：交互录入/验证，不使用fprintd、不改PAM、不安装库。`scripts/calibration-probe.py <标签>`：空载诊断，12秒期限、进入采集即取消；加 `--press-once` 则等待用户按压一次，首次阶段通过或要求重试时自动取消，总期限30秒。自动输入7/n，工作目录是private/内的临时目录，退出即删（含原图），旧模板不变；日志仍保留。取消3秒后兜底终止。单次模式已用假程序验证自动停止、删除临时图像、不动原模板。
- `private/`：测试时创建，权限 0700；文件以 umask 077 写入。上游示例会存模板 `test-storage.variant`，也可能存原始指纹图像 `enrolled.pgm` / `verify.pgm`，以及调试日志。整个目录被 git 忽略；不要上传原始生物特征数据。

## 交互测试

当前先做单次短按，不要直接重录15次：

```sh
python3 scripts/calibration-probe.py --press-once
```

等 `Calibration complete` 后静止按压约0.5–1秒并抬起，首次阶段结果后自动结束，不保存完整模板；日志为 `private/press-once-*.log`。若没有触发中途af，不能认为该分支已实测通过。

确认短按路径后才考虑完整交互录入：

```sh
bash scripts/fingerprint-test.sh enroll
```

没有设备权限时，它会打印当前节点的 `sudo setfacl -m u:$USER:rw /dev/bus/usb/BBB/DDD`。在终端手动执行该命令后，再运行脚本。只授权这个设备节点，不开放全部 USB、不添加持久规则；设备重枚举后需要重新授权。

- 可继续右中指 `7`（右食指为 `6`），更新提问选 `n`；保持手指离开，**等 `Calibration complete; place finger on sensor now` 后**再按压，勿按示例更早的 `Scan your finger now` 提前触摸。每次静止按约0.5–1秒再抬起，每轮再次等校准完成。`Frame buffer full; lift finger...`是抬手提醒，不是错误。
- 如果 `Calibration failed`、`swipe too short` 或卡住：Ctrl+C，最多等 3 秒退出。脚本先请求正常取消；示例若阻塞在同步输入，超时会用 SIGTERM 终止进程并由内核释放 USB 句柄，并非正常完成驱动清理。保留日志，先定位再改；不要靠放宽匹配阈值掩盖采集失败。
- 录入成功后：`bash scripts/fingerprint-test.sh verify`，选与录入一致的槽位（右中指7或右食指6）。先试本指，再在同槽位试其他手指是否被拒绝；错误手指出现MATCH就停止，不接入PAM。
- verify 会问 `Verify again? [Y/n]?`，输入 `y` 继续，`n` 结束。少量错误手指拒绝不能证明低误识率；先做至少 20 次本指及多根其他手指的初筛。
- 撤销临时授权：`sudo setfacl -x u:$USER /dev/bus/usb/BBB/DDD`（使用当时授权的节点；若已消失则无需操作）。
- 无系统安装需要回滚。实验数据不再需要时可自行删除 `private/`。

## 编译与非硬件复测

当前构建可直接复用：

```sh
export PKG_CONFIG_PATH="$PWD/work/deps/usr/lib/pkgconfig"
export LD_LIBRARY_PATH="$PWD/work/deps/usr/lib"
meson setup work/libfprint/build work/libfprint --prefix="$PWD/work/prefix" \
  -Ddrivers=elan -Ddoc=false -Dintrospection=false -Dinstalled-tests=false \
  -Dudev_rules=disabled -Dudev_hwdb=disabled
meson compile -C work/libfprint/build -j 4
meson test -C work/libfprint/build --print-errorlogs
work/libfprint/build/libfprint/sigfm/sigfm-tests
python3 tests/test-elan-capture.py
```

SIGFM 测试没有在该分支的 Meson test 清单中注册，所以必须单独执行。禁用 introspection 的构建不包含设备录制回放测试；后续完善测试覆盖时再开启，不能将跳过计为通过。

源仓库取法：

```sh
git init work/libfprint
git -C work/libfprint remote add origin https://gitlab.freedesktop.org/libfprint/libfprint.git
git -C work/libfprint fetch --depth=32 origin refs/merge-requests/530/head:mr-530
git -C work/libfprint checkout bc986621b906546836cb008355c1e8d5cd88a0db
```

## 后续判断

1. 可再做两次单次短按，助手读所有新增press-once日志；af未出现仍标未验证，不无限重复等触发。短按稳定后再讨论完整录入。
2. 采集失败就检查公共采集路径；采集成功但匹配失败，再看关键点与分数，不先降阈值。
3. 达到基本可用并完成错误手指初筛后，再讨论 Arch PKGBUILD、fprintd 接入、休眠恢复和锁屏。当前不动登录认证。
