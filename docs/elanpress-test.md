# 现成 elanpress 驱动的独立验证

## 为什么换路线

本机 `04f3:0c4d` / 协议读取FW `0x0187` / `150×52`。MR !530加局部修补仍有未明pre-scan状态；最新旧路径日志 `private/press-once-probe-20261208-165702.log` 校准通过后首次pre-scan立即返回`0xcc`，并非权限故障。不再继续逐个扩展未知码重试。

此前“filip-rs/elanpress仅适配0c6e”的排除不完整。[该仓库PR #16](https://github.com/filip-rs/libfprint/pull/16) 已合并对**同USB ID、同FW0187、同150×52**的支持，作者报告12阶段录入及验证通过。这只是他机证据，不保证本机可靠性或误识率。

固定源码：`https://github.com/filip-rs/libfprint`，`elanpress`分支提交`157f5d68a5a9abe610a0841165fcd814ba4c3b3d`。本地`work/elanpress/`，源码未改。

## 已核对的行为

- 设备从旧elan表移到elanpress，当前构建只启用elanpress。
- 不发`40 3f` pre-scan；读取图像与背景比较判断按下/移开，需10个连续clear帧才接受下一次按压。
- 落指后等待200ms，保存单帧，12次独立按压录入；验证/识别使用1次按压。质量失败可重试，但不会无止境挑选最高匹配分。
- 自带C实现的SIFT等匹配逻辑，未应用旧MR530的五份补丁，没有降低阈值或增加rev2410的session/rekey命令。
- 模板含图像数据（并非仅描述子），应按敏感生物特征保护。只有通过本指与未录入手指测试后才讨论系统认证。

## 当前验证结果

- 本机编译成功，基础unit-tests 3/3通过。完整Meson列表3通过、28跳过、1失败：`metainfo-validate`因上游issue URL不可达报警，不是驱动采集测试。未为此改源码。没有elanpress USB回放测试或安全评测通过的结论。
- 无按压探测 `private/elanpress-calibration-no-touch-20261208-170852.log`：识别`elanpress`，尺寸150×52，背景获取成功，连续3次clear（coverage0%、mean delta8–9），随后自动取消并关闭设备。取消造成示例退出码1是预期行为，不是失败；没有录入模板。
- 单次实机按压日志 `private/elanpress-press-once-probe-20261208-171355.log`：空载clear稳定；17:13:58.487首次touch（coverage95.7%、mean delta3630），200ms稳定等待后58.711再次touch（coverage100%、delta5000），58.712报告`Enroll stage 1 of 12 passed`。首次检测到手指至阶段通过约225ms，不是验证/解锁耗时。随后脚本预期取消、设备关闭，没有保存完整模板；此日志未验证抬手后接受下一次按压。
- 完整录入已通过：`private/elanpress/enroll-20261208-172338.log`完成12/12，期间11次`sensor clear, ready for the next press`，随后保存并正常关闭。`private/elanpress/test-storage.variant`为93747字节、0600；首次保存前的`Error loading storage, assuming it is empty`是此前无存储文件的提示，后续验证已成功载入12张模板图像。
- 验证 `private/elanpress/verify-20261208-172447.log`载入右中指模板，7次均`NO MATCH!`，得分顺序3、5、0、0、3、8、9，阈值12；每次均采到图像和特征，没有协议失败或质量重试，6次轮间clear。**用户明确7次全是录入的同一右中指**，所以本轮正确指0/7通过，是误拒，当前不可用于解锁。没有错误指数据；休眠恢复和安全误识率仍未知。
- 诊断脚本的两后端选择、12/15阶段结果解析、自动取消、临时图像删除及保留旧模板已用假程序回归；不是实机按压证据。

## 完整录入与验证入口（误拒未解决，暂不盲目重录）

完整入口已支持显式`--backend elanpress`，固定使用`work/elanpress/build`及`elanpress`驱动，数据在`private/elanpress/`（0700、umask077），不与旧`private/test-storage.variant`混用，不影响fprintd/PAM。用假例程测试两后端、录入/验证复用各自模板、stdin、权限、日志、参数和退出码，4项回归通过；这不是实机完整录入/匹配通过。

```sh
bash scripts/fingerprint-test.sh enroll --backend elanpress
```

- 选择`7`（右中指）并回车，后续一直使用右中指；这版不会问更新模板，不用输入`n`。
- 开始先离开，看到`captured background frame`再按约0.5秒。每次阶段通过后抬起，等`sensor clear, ready for the next press`再按；各次稍变落点，不滑动，也别一直按住。
- 录入需12个通过阶段，等程序正常结束；模板应保存在`private/elanpress/test-storage.variant`。重新录入同一编号会覆盖此隔离目录内该指模板；失败时不要自行把部分阶段当作完整模板。
- 日志`private/elanpress/enroll-*.log`，助手直接检查；若录入报错，先看日志，不继续验证不存在/旧的模板。

录入成功后再运行：

```sh
bash scripts/fingerprint-test.sh verify --backend elanpress
```

- 仍选`7`，先保持空载等背景，再用右中指测试，预期`MATCH!`。
- `Verify again? [Y/n]?`输入`y`可再试，抬起并等待clear后再按；输入`n`退出。
- 首轮用右中指测5次、另开一轮用未录入的手指（如右食指）测5次。**错误手指那轮仍选模板7，而不是选择6**，预期全部`NO MATCH!`；每轮用同一种手指，便于按两份日志区分。日志`private/elanpress/verify-*.log`。
- 任意未录入手指出现`MATCH!`就停止，不接系统认证、不调低阈值。各5次仅是基础筛查，不能证明安全误识率。
- 示例在`NO MATCH!`后退出码可能为1，这是正常拒绝，不应当成协议失败；多轮混测时退出码也不代表所有结果，须看每条`MATCH!/NO MATCH!`和重试/错误日志。

## 单次诊断（仅需短测时）

```sh
python3 scripts/calibration-probe.py --backend elanpress --press-once
```

脚本自动选7/n，不必输入。先保持手指离开，看到**“背景已获取，可以按压一次并抬起”**后，按住约0.5秒再抬起，不滑动。首次阶段结果后自动取消，不要求录入12次，也不保存完整模板。临时目录（含可能的图像）退出即删，日志留在`private/elanpress-press-once-*.log`；助手直接读取。

脚本每次动态检查USB节点，缺权限时打印当前节点的`sudo setfacl`命令；只手动执行这条授权命令，再普通用户重跑脚本。不要sudo运行整个诊断，不添加永久USB规则，不改PAM/锁屏。

空载探测（不要按压）可复测：

```sh
python3 scripts/calibration-probe.py --backend elanpress no-touch
```

## 重建

复用当前本地解包libgusb依赖，不安装到系统：

```sh
git clone --depth=1 -b elanpress --single-branch https://github.com/filip-rs/libfprint.git work/elanpress
# 确认HEAD为上述固定提交；若分支已前进，先取得并checkout固定提交再编译。
PKG_CONFIG_PATH="$PWD/work/deps/usr/lib/pkgconfig" LD_LIBRARY_PATH="$PWD/work/deps/usr/lib" \
meson setup work/elanpress/build work/elanpress --prefix="$PWD/work/elanpress-prefix" \
  -Ddrivers=elanpress -Ddoc=false -Dintrospection=false -Dinstalled-tests=false \
  -Dudev_rules=disabled -Dudev_hwdb=disabled
meson compile -C work/elanpress/build -j 4
LD_LIBRARY_PATH="$PWD/work/deps/usr/lib" meson test -C work/elanpress/build --suite unit-tests --print-errorlogs
```

旧路径源码、补丁和日志保留供查证，见`docs/mr530-test.md`；不再让用户继续旧路径重录。新旧模板互不兼容；后续如做持久录入，应另用隔离数据目录，不能混用。

## 离线定位同指误拒

`scripts/elanpress-template-check.c`仅通过公共反序列化API读取现有例程模板，用**未经修改的**elanpress图像特征及匹配实现计算；不创建设备上下文、不发USB命令、不输出图像字节、不写原模板。输出仅统计表，存`private/elanpress/template-check-*.txt`，编译产物`work/elanpress-template-check`。读取前后SHA256一致。

- 原布局150×52：12张自身匹配114–162对；不同采集之间双向132次比较全部低于12，最大9，**0/132通过**。这些比较相互依赖，不是132个独立验证样本，不能用作误识率估计。
- 原布局相邻像素相关性x约0.91–0.98、y约0.83–0.97。将数据简单重排52×150，或撤销驱动列优先变换后仍用150×52，均仍0/132，且邻像素连续性较差；没有证据支持直接换宽高/改步长。
- 原布局Lowe比率筛选后，132次中的候选对数0–17，只有8次候选数≥12，仅5次不同目标端点≥12，经过现有几何匹配后全≤9。即大多数比较**在几何筛选前就缺少足够候选**，不能只改几何容差/迭代次数来解释或解决全部误拒。
- 对比度40.8–69.6及144–211个特征点是归一化后的量，不证明原始脊线清晰。自身匹配正常也不证明跨按压重复性；模板反序列化成功不能单独证明采集正确。
- 代码审查未找出已证实的持久化/宽高或角度符号错误；单向描述子配对、粗到细拟合提前终止等限制是否影响本机尚未证实，不为此直接改驱动。
- 离线特征与图像内容对照（`scripts/elanpress-offline.py`，输出`private/elanpress/offline-report.json`，仅统计、不改模板、合成对照自测通过）：
  - **排除SIFT实现/几何匹配缺陷**：对12张图施加已知平移`(1,0)..(5,3)`、旋转`±10°`、10%缩放/错切、3px弹性形变或`std=30`白噪声，`elanpress`与OpenCV 5.1 SIFT均稳定通过（40–160对）。而12张实拍跨图互比中，elanpress SIFT、OpenCV SIFT、独立OpenCV BF+RANSAC、RootSIFT、放宽特征点阈值、2×上采样、CLAHE/模糊/高通/局部对比度归一化仍几乎全拒（0/132至2/132，最大9–14）。
  - **排除像素布局/宽高比/静态固定噪声主导**：12张图确含清晰指纹脊线（周期6.7–10.3px、方向相干度中位0.60–0.89、无ADC截断）。高通刚体NCC证实`{5, 6, 11}`三图真实重叠约65–80%（`5↔11`、`6↔11`、`5↔6`三角闭合误差约1–2px/1–3°，局部30×24块NCC最高0.83）。仿射ECC奇异值约`[1.03, 0.99]`（近似正方形像素），仿射校正后SIFT分反降或不变（`9→7`、`6→6`、`0→0`）；减去12图高通均值亦无改善（`5→11: 6`）。
  - **实测到的两项直接因素**：(1) 150×52窄条上66对中仅约6对有明显无歧义重叠（`peak1≥0.45`且峰差`≥0.12`）；(2) 即使在已证实65–80%重叠的`img5↔img11`内，关键点2.5px位置重复率仅36%（含尺度+方向仅22%），即便按真值位姿投影计算描述子，中位L2仍高达359.5（可重复点最小241.9、中位333.2），导致大多数真匹配被0.8比率筛掉。
  - **尚无法仅凭已保存模板区分的问题**：`elanpress`跳过`0x40 0x23`硬件校准，且落指200ms后仅取1帧并做全局分位数归一化。无法仅从已归一化单帧判断跨按压差异（`ECC≈0.62`、`L2≈333`）来自传感器未校准/200ms未稳/单帧采集本身，还是物理接触形变+窄条位移。另查上游均无现成修复：[Issue #7](https://github.com/filip-rs/libfprint/issues/7)（`04f3:0c6e` 150×52：`GxGLazar`升级SIFT后轻按仅5/15、重按才15/15，`coolstrong`仍0/15，均0–3对）与[Issue #12](https://github.com/filip-rs/libfprint/issues/12)（2026-12-06升级SIFT后录入12/12但立即验证仅0–9对，尚无回复）；其他fork和公开项目亦未见针对`150×52`该问题的现成方案。
- **结论**：误拒不是`elanpress-sift.c`/布局/宽高比bug，而是150×52条形图像在跨按压时的重叠稀疏与脊线尺度差异过大；需进一步区分“采集阶段（未校准/200ms单帧）”与“物理按压/位移”哪个为主因。未获明确原因前不降阈值、不接PAM。

复现（需前文已构建的新库和本地依赖）：

```sh
umask 077
export PKG_CONFIG_PATH="$PWD/work/deps/usr/lib/pkgconfig"
export LD_LIBRARY_PATH="$PWD/work/elanpress/build/libfprint:$PWD/work/deps/usr/lib"
cc -O2 -Wall -Wextra -Werror -Iwork/elanpress -Iwork/elanpress/libfprint \
  -Iwork/elanpress/build/libfprint -Iwork/elanpress/libfprint/drivers \
  scripts/elanpress-template-check.c work/elanpress/libfprint/drivers/elanpress-match.c \
  work/elanpress/libfprint/drivers/elanpress-sift.c \
  $(pkg-config --cflags --libs gio-2.0 gusb) -Lwork/elanpress/build/libfprint \
  -lfprint-2 -lm -o work/elanpress-template-check
work/elanpress-template-check private/elanpress/test-storage.variant stored \
  > private/elanpress/template-check-stored.txt
# 可将stored替换为reshape或undo-rotation；仅离线诊断，不修改模板。
```


## 协议调查的限制

只读调查发现rev2410社区驱动将`0xcc`视作session/key问题，但**不能直接套到FW0187**。旧驱动把EP83下一包归给当前命令，没有命令标识；但没有证据证明`40 31` LED命令会留下应用层ACK。不可把`0xcc`简单当ACK，也不可把`0xaf`简单当抬手。新驱动绕开这条预扫描路径，不代表这些状态码已经被解码。
