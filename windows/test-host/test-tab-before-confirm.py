"""Private TSF + GNU Emacs inline Tab ownership regression, with real app dispatch."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess


def main():
    parser = argparse.ArgumentParser()
    for name in ('installed-receipt', 'tsf-host', 'artifacts'):
        parser.add_argument('--' + name, required=True)
    parser.add_argument('--core')
    parser.add_argument('--direct', action='store_true')
    parser.add_argument('--cold-load', type=int, default=45)
    parser.add_argument('--pending-ack', action='store_true')
    parser.add_argument('--burst', action='store_true')
    parser.add_argument('--hold-prior-ack', action='store_true')
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[2]
    artifacts = Path(args.artifacts).resolve()
    artifacts.mkdir(parents=True, exist_ok=False)
    installed = json.loads(Path(args.installed_receipt).read_text(encoding='utf-8-sig'))
    files = installed['files']
    dictionary = artifacts / 'dictionary.utf8'
    dictionary.write_text('かな /仮名/佳奈/\nかんじ /漢字/幹事/\n', encoding='utf-8')
    inline = artifacts / 'inline'
    inline.mkdir()
    env = os.environ.copy()
    env.update(DDSKK_DICTIONARY_FILES=str(dictionary), DDSKK_HARNESS_DIAGNOSTICS='1',
               NATIVEIME_TEST_CALLBACK_IO_PROBE='1',
               INLINE_TEST_ARTIFACTS=str(artifacts), INLINE_TEST_PIDFILE=str(inline / 'pid'),
               INLINE_TEST_LOG=str(inline / 'emacs.log'), NELISP_IME_INLINE_DIR=str(inline),
               INLINE_TEST_PAIR='')
    if 'policy' in files and 'manifest' in files:
        env['DDSKK_HOST_POLICY_EXECUTABLE'] = files['policy']['path']
        env['DDSKK_HOST_BUNDLE_MANIFEST'] = files['manifest']['path']
    if args.direct:
        env['DDSKK_HARNESS_DIRECT_KEYDOWN'] = '1'
    emacs_exe = str(Path(shutil.which('emacs.exe')).resolve())
    powershell = str(Path(shutil.which('pwsh.exe')).resolve())
    command = [powershell, '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File',
               str(root / 'windows/test-host/run-harness.ps1'), '-DllPath', files['shim']['path'],
               '-CoreDllPath', args.core or files['core']['path'],
               '-TsfHostExe', str(Path(args.tsf_host).resolve()),
               '-EngineHostPath', files['host']['path'], '-EngineExecutablePath', files['runtime']['path'],
               '-RepositoryPath', installed['repository'], '-LocalConversion', '1',
               '-InlinePreedit', '-InlineDirectory', str(inline), '-InlinePidFile', str(inline / 'pid'),
               '-ArtifactDirectory', str(artifacts), '-ColdLoadSleepSec', str(args.cold_load),
               '-DebugLog', '-TsfHostTimeoutSec', '90', '-Script',
               'WAIT2500 CTX2 a i SPACE WAIT3000 ENTER CTX1 K a n a SPACE SETTLE10000 '
               'ENTER WAIT100 WAIT500 K a n j i WAIT500 TAB TAB WAIT500 '
               'STAB CTRLTAB ALTTAB WINTAB RWINTAB ENTER WAIT100 WAIT500 '
               'K a n j i SPACE SETTLE10000 WAIT500 TAB TAB WAIT500 '
               'STAB CTRLTAB ALTTAB WINTAB RWINTAB ENTER WAIT100 WAIT500 TAB WAIT500']
    if args.pending_ack:
        command[-1] = command[-1].replace(
            'RWINTAB ENTER WAIT100 WAIT500 TAB WAIT500',
            'RWINTAB ASYNCWRITE ENTER TAB ASYNCFLUSH WAIT100 WAIT500 TAB WAIT500')
    if args.burst or args.hold_prior_ack:
        command[-1] = 'KEYGAP0 ' + command[-1].replace(
            'ENTER WAIT100 WAIT500 K a n j i WAIT500 TAB TAB WAIT500',
            ('ASYNCWRITE ENTER K a n j i TAB TAB STAB CTRLTAB ALTTAB WINTAB RWINTAB ASYNCFLUSH WAIT500'
             if args.hold_prior_ack else 'ENTER K a n j i TAB TAB WAIT500'), 1)
    with (artifacts / 'emacs.stderr.log').open('w', encoding='utf-8') as emacs_log:
        emacs = subprocess.Popen([emacs_exe, '-Q', '--batch', '-L', str(root / 'emacs'),
                                  '-l', str(root / 'windows/test-host/tab-before-confirm-emacs.el')],
                                 cwd=root, env=env, stdout=emacs_log, stderr=subprocess.STDOUT)
        try:
            harness = subprocess.Popen(command, cwd=root, env=env, stdout=subprocess.PIPE,
                                       stderr=subprocess.PIPE, encoding='utf-8', errors='replace')
            try:
                stdout, stderr = harness.communicate(timeout=180)
            except subprocess.TimeoutExpired:
                subprocess.run([str(Path(os.environ['SystemRoot']) / 'System32/taskkill.exe'),
                                '/PID', str(harness.pid), '/T', '/F'], capture_output=True)
                harness.communicate()
                raise
            result = subprocess.CompletedProcess(command, harness.returncode, stdout, stderr)
            (artifacts / 'harness.log').write_text(result.stdout + result.stderr, encoding='utf-8')
        finally:
            (inline / 'stop').write_text('stop', encoding='ascii')
            try:
                emacs.wait(timeout=10)
            except subprocess.TimeoutExpired:
                emacs.kill()
                emacs.wait()
    log = (inline / 'emacs.log').read_text(encoding='utf-8')
    tabs = re.findall(r'^TAB_APPLICATION .*$', log, re.MULTILINE)
    receipt = dict(harness_exit=result.returncode, emacs_exit=emacs.returncode,
                   tab_events=tabs, direct=args.direct, pending_ack=args.pending_ack,
                   burst=args.burst, hold_prior_ack=args.hold_prior_ack,
                   core=str(Path(args.core or files['core']['path']).resolve()), passed=False,
                   core_sha256=hashlib.sha256(Path(args.core or files['core']['path']).read_bytes()).hexdigest(),
                   installed_receipt_sha256=hashlib.sha256(Path(args.installed_receipt).read_bytes()).hexdigest())
    (artifacts / 'receipt.json').write_text(json.dumps(receipt, ensure_ascii=False, indent=2), encoding='utf-8')
    assert result.returncode == 0 and emacs.returncode == 0, receipt
    assert len(tabs) == (6 if args.pending_ack else 5), tabs
    assert all('claimed=t ' in line for line in tabs[:4]), tabs
    assert all('claimed=nil ' in line for line in tabs[4:]), tabs
    if args.burst:
        # The genuine TCP render can follow the raw burst callback. Observe
        # its eventual current reading, without inserting a wait between keys.
        assert 'RENDER 4 ▽かんじ cursor=1' in log, log
    else:
        assert all('▽かんじ' in line for line in tabs[:2]), tabs
    assert all('▼漢字' in line for line in tabs[2:4]), tabs
    if args.hold_prior_ack:
        for line in tabs[:2]:
            before, after = re.search(r' before=("(?:\\.|[^"\\])*") after=("(?:\\.|[^"\\])*")', line).groups()
            assert before == after and before in ('""', '"仮名"'), line
    else:
        assert all('before="仮名" after="仮名"' in line for line in tabs[:2]), tabs
    assert all('before="仮名かんじ" after="仮名かんじ"' in line for line in tabs[2:4]), tabs
    if not args.pending_ack:
        assert 'before="仮名かんじ漢字"' in tabs[4], tabs
    native = '\n'.join(path.read_text(encoding='utf-8')
                       for path in artifacts.glob('harness-*/tsf.stdout.log'))
    for modifier in ('STAB', 'CTRLTAB', 'ALTTAB', 'WINTAB', 'RWINTAB'):
        rows = re.findall(r'^KEYLAT token=' + modifier + r' .*$', native, re.MULTILINE)
        assert len(rows) == (3 if args.hold_prior_ack else 2) and all('claimed=0 ' in row for row in rows), (modifier, rows)
    if args.hold_prior_ack:
        held = native.split('AFTER ASYNCWRITE ', 1)[1].split('AFTER ASYNCFLUSH ', 1)[0]
        assert 'EDIT_ASYNC queued=' in held and held.count('branch=confirmation-queue') >= 5, held
        assert len(re.findall(r'^KEYBRANCH vk=09 branch=inline-tab .*frontend_preedit=0$',
                              held, re.MULTILINE)) == 2, held
    assert re.search(r'^AFTER WAIT100 BUF=\[仮名かんじ漢字\] .* COMP=-$', native, re.MULTILINE), native[-2000:]
    callback_io = re.findall(r'^CALLBACK_IO hooks=(\d+) mask=(\d+) pipe_io=(\d+) blocking_waits=(\d+)$',
                             native, re.MULTILINE)
    assert callback_io and all(int(row[0]) > 0 and row[2:] == ('0', '0')
                               for row in callback_io), callback_io
    assert 'exited=False' not in result.stdout, result.stdout[-1000:]
    assert re.search(r'HARNESS_HOST_EXITED pid=\d+ exited=True', result.stdout), result.stdout[-1000:]
    receipt['passed'] = True
    receipt['callback_io_records'] = len(callback_io)
    (artifacts / 'receipt.json').write_text(json.dumps(receipt, ensure_ascii=False, indent=2), encoding='utf-8')
    print(json.dumps({key: receipt[key] for key in
                      ('passed', 'direct', 'pending_ack', 'core_sha256', 'callback_io_records')}))


if __name__ == '__main__':
    main()
