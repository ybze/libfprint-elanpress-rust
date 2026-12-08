#!/usr/bin/env bash
# Run uninstalled upstream examples; never changes fprintd or PAM.
set -euo pipefail
umask 077
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
usage() {
    echo "用法：bash scripts/fingerprint-test.sh {enroll|verify} [--backend {mr530|elanpress}]" >&2
    exit 2
}
case ${1:-} in
    enroll|verify) mode=$1 ;;
    *) usage ;;
esac
backend=mr530
if (( $# > 1 )); then
    (( $# == 3 )) && [[ $2 == --backend ]] || usage
    backend=$3
fi
case $backend in
    mr530) build="$root/work/libfprint/build"; driver=elan; data_dir="$root/private" ;;
    elanpress) build="$root/work/elanpress/build"; driver=elanpress; data_dir="$root/private/elanpress" ;;
    *) usage ;;
esac
if (( EUID == 0 )); then
    echo "请用普通用户运行；仅 USB 授权命令需要 sudo。" >&2
    exit 1
fi
example="$build/examples/$mode"
if [[ ! -x $example ]]; then
    echo "找不到已编译程序：$example" >&2
    exit 1
fi
mapfile -t devices < <(lsusb -d 04f3:0c4d | awk '{gsub(":", "", $4); print "/dev/bus/usb/" $2 "/" $4}')
if (( ${#devices[@]} != 1 )); then
    echo "需要恰好一个 04f3:0c4d 设备，实际找到 ${#devices[@]} 个。" >&2
    exit 1
fi
if [[ ! -r ${devices[0]} || ! -w ${devices[0]} ]]; then
    echo "设备尚无读写权限，请先在终端运行（仅授权当前 USB 节点）：" >&2
    printf 'sudo setfacl -m u:%s:rw %q\n' "$(id -un)" "${devices[0]}" >&2
    echo "然后重新运行本脚本；设备重枚举后可能需要重新授权。" >&2
    exit 1
fi
mkdir -p "$root/private"
chmod 700 "$root/private"
mkdir -p "$data_dir"
chmod 700 "$data_dir"
cd "$data_dir"
export LD_LIBRARY_PATH="$build/libfprint:$root/work/deps/usr/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export FP_DRIVERS_ALLOWLIST="$driver"
export G_MESSAGES_DEBUG=all
log="$mode-$(date +%Y%m%d-%H%M%S).log"
echo "独立测试：不影响系统认证。指纹模板、图像和日志仅存入 $PWD。"
if [[ $backend == elanpress ]]; then
    if [[ $mode == enroll ]]; then
        echo "选择手指（右食指6，右中指7），无需输入 n；将录入12次独立按压。"
    else
        echo "选择已录入的模板编号（如7）；换其他手指测试时仍选同一模板编号。"
        echo "观察 MATCH! / NO MATCH!；Verify again? 输入 y 继续，n 退出。"
    fi
    echo "首次保持离开，等 captured background frame 后再按压约0.5秒。"
    echo "每次阶段通过后抬起，等 sensor clear, ready for the next press 再按；不滑动。"
else
    echo "选择手指（右食指6，右中指7）；输入 n 后保持离开，等 Calibration complete 提示再按压。"
    echo "若询问是否更新已有指纹，首次测试输入 n 并回车。"
    echo "按压后抬起，不滑动；录入时各次稍微改变落点。"
fi
echo "录入时同一手指各次稍微改变落点；重录会覆盖此目录中同一手指的旧模板。"
echo "Ctrl+C 取消，最多等待 3 秒。"
echo "日志：$PWD/$log"
# printf prompts in the examples otherwise remain buffered behind tee.
# Keep stdin attached even though the child runs in the background, so this
# shell can handle Ctrl+C while the example blocks in getchar().
child=
watchdog=
cancel_test() {
    [[ -n $child ]] || return 0
    kill -INT "$child" 2>/dev/null || return 0
    if [[ -z $watchdog ]]; then
        echo "正在取消；若示例阻塞在输入提示，3 秒后终止它。" >&2
        (sleep 3; kill -TERM "$child" 2>/dev/null || :) &
        watchdog=$!
    fi
}
trap cancel_test INT TERM
stdbuf -oL -eL "$example" <&0 > >(tee "$log") 2>&1 &
child=$!
status=0
while :; do
    if wait "$child"; then
        status=0
        break
    else
        status=$?
    fi
    # A trapped signal interrupts wait before the child has actually exited.
    kill -0 "$child" 2>/dev/null || break
done
trap '' INT TERM
if [[ -n $watchdog ]]; then
    kill "$watchdog" 2>/dev/null || :
    wait "$watchdog" 2>/dev/null || :
fi
exit "$status"
