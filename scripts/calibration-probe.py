#!/usr/bin/env python3
"""Calibration-only diagnostic, or one press with --press-once.

Uses the local enrollment example, never writes system enrollment/PAM data.
Default: keep fingers off; cancel on capture entry. With --press-once: wait for
calibration complete, press once and lift; cancel after the first stage result.
Logs remain private; temporary images are deleted on exit. Not an accuracy test.
"""
import argparse
import datetime
import os
import re
from pathlib import Path
import selectors
import signal
import subprocess
import tempfile
import time

root = Path(__file__).resolve().parents[1]
os.umask(0o077)
private = root / 'private'
private.mkdir(mode=0o700, exist_ok=True)
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('label', nargs='?', default='probe')
parser.add_argument('--press-once', action='store_true')
parser.add_argument('--backend', choices=('mr530', 'elanpress'), default='mr530')
args = parser.parse_args()
label = args.label
if not label.replace('-', '').isalnum():
    raise SystemExit('label must be alphanumeric or hyphenated')
# USB nodes change on re-enumeration; a one-node ACL does not follow them.
listing = subprocess.run(['lsusb', '-d', '04f3:0c4d'], capture_output=True, text=True)
nodes = []
for line in listing.stdout.splitlines():
    parts = line.split()
    if len(parts) >= 4 and parts[0] == 'Bus' and parts[2] == 'Device':
        bus, device = parts[1], parts[3].rstrip(':')
        if bus.isdecimal() and device.isdecimal():
            nodes.append(Path('/dev/bus/usb') / bus / device)
if len(nodes) != 1:
    raise SystemExit(f'需要恰好一个04f3:0c4d设备，实际找到{len(nodes)}个。')
if not os.access(nodes[0], os.R_OK | os.W_OK):
    print('当前USB节点缺少访问权限（设备重枚举后临时授权会丢失）。')
    print(f'请先执行：sudo setfacl -m u:{os.getuid()}:rw {nodes[0]}')
    raise SystemExit('然后用普通用户重新运行本脚本；不需要sudo运行整个脚本。')
prefix = 'press-once-' if args.press_once else 'calibration-'
if args.backend == 'elanpress':
    prefix = 'elanpress-' + prefix
build = root / 'work' / ('elanpress' if args.backend == 'elanpress' else 'libfprint') / 'build'
log = private / (prefix + label + '-' + datetime.datetime.now().strftime('%Y%m%d-%H%M%S') + '.log')
if args.press_once:
    ready = '背景已获取，可以按压' if args.backend == 'elanpress' else 'Calibration complete'
    print(f'单次诊断（{args.backend}）：先离开传感器，等“{ready}”后按压一次再抬起。', flush=True)
    print('第一次阶段结果后自动取消；不保存录入模板，临时图像退出即删除。', flush=True)
    print('日志：', log, flush=True)
pending = b''
env = os.environ.copy()
env['LD_LIBRARY_PATH'] = str(build / 'libfprint') + ':' + str(root / 'work/deps/usr/lib')
env['FP_DRIVERS_ALLOWLIST'] = 'elanpress' if args.backend == 'elanpress' else 'elan'
env['G_MESSAGES_DEBUG'] = 'all'
data = b''
reason = 'process exited'
with tempfile.TemporaryDirectory(prefix='calibration-probe-', dir=private) as workdir, log.open('wb') as output:
    p = subprocess.Popen(['stdbuf', '-oL', '-eL', str(build / 'examples/enroll')],
                         cwd=workdir, env=env, stdin=subprocess.PIPE,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    p.stdin.write(b'7\nn\n')
    p.stdin.close()
    selector = selectors.DefaultSelector()
    selector.register(p.stdout, selectors.EVENT_READ)
    deadline = time.monotonic() + (30 if args.press_once else 12)
    try:
        while time.monotonic() < deadline:
            if not selector.select(0.1):
                continue
            chunk = os.read(p.stdout.fileno(), 65536)
            if not chunk:
                break
            output.write(chunk)
            data += chunk
            if args.press_once:
                pending += chunk
                while b'\n' in pending:
                    line, pending = pending.split(b'\n', 1)
                    if args.backend == 'elanpress' and b'captured background frame' in line:
                        print('背景已获取，可以按压一次并抬起。', flush=True)
                    if any(s in line for s in (b'Calibration complete;', b'keep finger off', b'Mid-capture 0xaf', b'Frame buffer full;', b'Enroll stage', b'Enroll failed')):
                        print(line.decode(errors='replace'), flush=True)
                if b'Enroll stage ' in data:
                    reason = 'first stage result reached; cancelling single-press diagnostic'
                    break
            elif ((args.backend == 'mr530' and b'[elan] CAPTURE_NUM_STATES entering state 0' in data)
                  or (args.backend == 'elanpress' and data.count(b'poll: clear') >= 3)):
                reason = 'no-touch readiness reached; cancelling diagnostic'
                break
        else:
            reason = 'diagnostic deadline reached'
    finally:
        if p.poll() is None:
            p.send_signal(signal.SIGINT)
            try:
                p.wait(timeout=3)
            except subprocess.TimeoutExpired:
                p.terminate()
                try:
                    p.wait(timeout=2)
                except subprocess.TimeoutExpired:
                    p.kill()
                    p.wait()
        tail = p.stdout.read()
        output.write(tail)
        data += tail
        p.stdout.close()
        selector.close()
print('Log:', log)
print(reason, '; exit:', p.returncode)
if args.press_once:
    if re.search(rb'Enroll stage 1 of \d+ passed\.', data):
        print('单次采集阶段通过；诊断已自动取消，尚未完成整次录入。')
    elif b'Enroll stage ' in data:
        print('本次采集要求重试；单次诊断已结束。')
    else:
        print('未完成本次阶段，请让助手检查上方日志。')
else:
    for line in data.decode(errors='replace').splitlines():
        if any(s in line for s in ('calibration mean:', 'calibration status:', 'Calibration failed', 'Enroll stage', 'pre-scan response:', 'CALIBRATE_NUM_STATES completed successfully', 'captured background frame', 'poll: clear', 'Selected device', 'dimensions')):
            print(line)
