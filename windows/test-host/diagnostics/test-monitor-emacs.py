"""Exercise real owned subprocess timeouts and native metadata capture."""
import importlib.util
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.dont_write_bytecode = True
SPEC = importlib.util.spec_from_file_location('monitor', Path(__file__).with_name('monitor-emacs.py'))
M = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(M)
SAMPLER = Path(sys.argv.pop(1)).resolve()


class MonitorTest(unittest.TestCase):
    def run_case(self, mode, duration):
        with tempfile.TemporaryDirectory() as temporary:
            target = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(30)'],
                                      creationflags=subprocess.CREATE_NO_WINDOW)
            try:
                original = M.invoke
                fake_client = str(Path(temporary, 'owned-fake-client.exe').resolve())

                def invoke(command, timeout):
                    if command[0] != fake_client:
                        return original(command, timeout)
                    self.assertEqual(command[-2:], ['--eval', '(emacs-pid)'])
                    program = ('import time; time.sleep(10)' if mode == 'timeout'
                               else f'print({target.pid + (1 if mode == "mismatch" else 0)})')
                    return original([sys.executable, '-c', program], timeout)

                folder = Path(temporary, 'capture')
                with patch.object(M, 'invoke', invoke):
                    code = M.main(['--sampler', str(SAMPLER), '--pid', str(target.pid),
                                   '--emacsclient', fake_client, '--server-file', 'owned-test',
                                   '--duration', str(duration), '--interval', '2', '--artifacts', str(folder)])
                import json
                receipt = json.loads((folder / 'receipt.json').read_text())
                self.assertIsNone(target.poll(), 'Sampler must leave target alive')
                return code, receipt
            finally:
                target.terminate()
                target.wait(timeout=3)

    def test_healthy_start_capture_only(self):
        code, receipt = self.run_case('healthy', 2)
        self.assertEqual(code, 0)
        self.assertTrue(receipt['identity_verified'])
        self.assertEqual(len(receipt['captures']), 1)
        self.assertEqual(receipt['captures'][0]['reason'], 'start')

    def test_timeout_captures_and_remains_unknown(self):
        code, receipt = self.run_case('timeout', 4)
        self.assertEqual(code, 1)
        self.assertEqual(receipt['probes'][0]['status'], 'TIMEOUT')
        self.assertEqual(receipt['captures'][0]['reason'], 'probe-timeout')
        self.assertEqual(receipt['hang_verdict'], 'UNDETERMINED')
        self.assertLess(receipt['duration_seconds'], 8)

    def test_wrong_pid_stops_without_sampling(self):
        code, receipt = self.run_case('mismatch', 2)
        self.assertEqual(code, 1)
        self.assertEqual(receipt['probes'][0]['status'], 'PID_MISMATCH')
        self.assertEqual(receipt['captures'], [])


if __name__ == '__main__':
    unittest.main()
