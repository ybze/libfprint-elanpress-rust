#!/usr/bin/env python3
"""Exercise the real wrapper with fake examples and an isolated USB-node path."""
import json
import os
from pathlib import Path
import stat
import subprocess
import tempfile
import unittest

SOURCE = Path(__file__).resolve().parents[1] / 'scripts/fingerprint-test.sh'


@unittest.skipIf(os.geteuid() == 0, 'wrapper intentionally refuses root')
class FingerprintScriptTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='fingerprint-script-test-')
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.node = self.root / 'usb/003/005'
        self.node.parent.mkdir(parents=True)
        self.node.touch(mode=0o600)
        script = SOURCE.read_text()
        # Redirect only the hardcoded USB filesystem prefix; do not use real USB.
        self.assertEqual(script.count('/dev/bus/usb/'), 1)
        script = script.replace('/dev/bus/usb/', str(self.root / 'usb') + '/')
        self.script = self.root / 'scripts/fingerprint-test.sh'
        self.script.parent.mkdir()
        self.script.write_text(script)
        self.bin = self.root / 'bin'
        self.bin.mkdir()
        lsusb = self.bin / 'lsusb'
        lsusb.write_text('''#!/bin/sh
case ${FAKE_USB_COUNT:-1} in
  0) exit 0 ;;
  2) echo 'Bus 003 Device 005: ID 04f3:0c4d fake' ;;
esac
echo 'Bus 003 Device 005: ID 04f3:0c4d fake'
''')
        lsusb.chmod(0o700)
        for source in ('libfprint', 'elanpress'):
            for mode in ('enroll', 'verify'):
                example = self.root / f'work/{source}/build/examples/{mode}'
                example.parent.mkdir(parents=True, exist_ok=True)
                example.write_text('''#!/usr/bin/python3
import json, os, sys
from pathlib import Path
finger = sys.stdin.readline().strip()
p = Path('test-storage.variant')
if Path(sys.argv[0]).name == 'enroll':
    p.write_text('synthetic:' + os.environ['FP_DRIVERS_ALLOWLIST'] + ':' + finger)
print('FAKE ' + json.dumps(dict(cwd=os.getcwd(), driver=os.environ['FP_DRIVERS_ALLOWLIST'],
    ld=os.environ['LD_LIBRARY_PATH'], finger=finger,
    template=p.read_text() if p.exists() else None)), flush=True)
sys.exit(int(os.environ.get('FAKE_EXIT', '0')))
''')
                example.chmod(0o700)
        self.env = dict(os.environ, PATH=str(self.bin) + ':' + os.environ['PATH'])

    def run_wrapper(self, *args, **env):
        return subprocess.run(['bash', str(self.script), *args], input='7\n',
                              capture_output=True, text=True,
                              env=dict(self.env, **env), timeout=8)

    def fake_record(self, result):
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return json.loads(next(s[5:] for s in result.stdout.splitlines() if s.startswith('FAKE ')))

    def test_backend_isolation_and_verify_reuses_template(self):
        for backend, source, driver, subdir in (
                ('mr530', 'libfprint', 'elan', ''),
                ('elanpress', 'elanpress', 'elanpress', 'elanpress')):
            # Also checks the existing one-argument default remains MR530.
            extra = [] if backend == 'mr530' else ['--backend', backend]
            enrolled = self.fake_record(self.run_wrapper('enroll', *extra))
            directory = self.root / 'private' / subdir
            self.assertEqual(enrolled['cwd'], str(directory))
            self.assertEqual(enrolled['driver'], driver)
            self.assertTrue(enrolled['ld'].startswith(str(self.root / f'work/{source}/build/libfprint') + ':'))
            self.assertEqual(enrolled['finger'], '7')
            self.assertEqual(enrolled['template'], 'synthetic:' + driver + ':7')
            verified = self.fake_record(self.run_wrapper('verify', *extra))
            self.assertEqual(verified['template'], enrolled['template'])
            self.assertEqual(stat.S_IMODE(directory.stat().st_mode), 0o700)
            self.assertEqual(stat.S_IMODE((directory / 'test-storage.variant').stat().st_mode), 0o600)
            for mode in ('enroll', 'verify'):
                logs = list(directory.glob(mode + '-*.log'))
                self.assertEqual(len(logs), 1)
                self.assertIn('FAKE ', logs[0].read_text())
                self.assertEqual(stat.S_IMODE(logs[0].stat().st_mode), 0o600)
        self.assertEqual((self.root / 'private/test-storage.variant').read_text(), 'synthetic:elan:7')

    def test_invalid_arguments(self):
        for args in ([], ['oops'], ['enroll', '--backend'],
                     ['enroll', '--backend', 'unknown'], ['verify', 'elanpress'],
                     ['enroll', '--backend', 'elanpress', 'extra']):
            with self.subTest(args=args):
                self.assertEqual(self.run_wrapper(*args).returncode, 2)
        self.assertFalse((self.root / 'private').exists())

    def test_missing_device_or_permission_stops_before_example(self):
        for count in ('0', '2'):
            r = self.run_wrapper('enroll', '--backend', 'elanpress', FAKE_USB_COUNT=count)
            self.assertNotEqual(r.returncode, 0)
            self.assertNotIn('FAKE ', r.stdout)
        self.node.chmod(0o400)
        r = self.run_wrapper('enroll', '--backend', 'elanpress')
        self.assertNotEqual(r.returncode, 0)
        self.assertIn('sudo setfacl', r.stderr)
        self.assertNotIn('FAKE ', r.stdout)
        self.assertFalse((self.root / 'private').exists())

    def test_child_failure_status_is_not_hidden_by_tee(self):
        r = self.run_wrapper('verify', '--backend', 'elanpress', FAKE_EXIT='7')
        self.assertEqual(r.returncode, 7)
        self.assertIn('FAKE ', r.stdout)


if __name__ == '__main__':
    unittest.main()
