"""Measure private provider replay, session and maintenance tails without builds.

Each scenario owns a fresh kill-on-close host/runtime job and all writable data.
Normal runtime GC remains enabled. Explicit GC and idle overlap are labeled.
"""
import argparse
import concurrent.futures
import ctypes as C
from ctypes import wintypes as W
import hashlib
import importlib.util
import json
import math
import os
from pathlib import Path
import statistics
import sys
import threading
import time
import uuid

sys.dont_write_bytecode = True
SPEC = importlib.util.spec_from_file_location('tail_transport', Path(__file__).with_name('host-contracts.py'))
T = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(T)


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def summary(values):
    ordered = sorted(values)
    return dict(n=len(values), p50_ms=statistics.median(values),
                p95_ms=ordered[math.ceil(.95 * len(values)) - 1], max_ms=max(values))


def scalar_hex(text):
    return ''.join(format(ord(char), '06x') for char in text)


def candidates(reply):
    fields = reply.split()
    assert fields[:2] == ['STATE', 'candidate'], reply[:150]
    return fields[-1].split(',')


def verify_candidates(reply, expected):
    actual = candidates(reply)
    assert actual == [scalar_hex(value) for value in expected], (len(actual), len(expected), actual[:2])


class Memory(C.Structure):
    _fields_ = [('cb', W.DWORD), ('PageFaultCount', W.DWORD),
                *[(name, C.c_size_t) for name in ('PeakWorkingSetSize', 'WorkingSetSize',
                  'QuotaPeakPagedPoolUsage', 'QuotaPagedPoolUsage', 'QuotaPeakNonPagedPoolUsage',
                  'QuotaNonPagedPoolUsage', 'PagefileUsage', 'PeakPagefileUsage')]]


def rss(pid):
    handle = T.api('OpenProcess', W.HANDLE, W.DWORD, W.BOOL, W.DWORD)(0x410, False, pid)
    assert handle, ('OpenProcess', pid)
    try:
        memory = Memory(cb=C.sizeof(Memory))
        fn = C.WinDLL('psapi').GetProcessMemoryInfo
        fn.argtypes, fn.restype = [W.HANDLE, W.LPVOID, W.DWORD], W.BOOL
        assert fn(handle, C.byref(memory), C.sizeof(memory))
        return dict(working_set_bytes=memory.WorkingSetSize, peak_working_set_bytes=memory.PeakWorkingSetSize)
    finally:
        T.close(handle)


def exercise(args, scenario):
    run = args.artifacts / scenario
    run.mkdir(parents=True, exist_ok=False)
    normal = ['仮名', '哉', '金', '加奈', '佳奈', '香奈']
    heavy = ['候補' + str(index) + '漢' * 24 for index in range(256)]
    entries = [('かな', normal), ('か', ['蚊', '科']), ('さ', ['差', '左']), ('こう', heavy)]
    for length in (4, 16, 48, 128, 256):
        entries.append(('か' * length, ['長文' + str(length), '別候補' + str(length)]))
    dictionary = run / 'dictionary.utf8'
    dictionary.write_text(';; okuri-ari entries.\n;; okuri-nasi entries.\n' + ''.join(
        reading + ' /' + '/'.join(words) + '/\n' for reading, words in entries), encoding='utf-8')
    user = run / 'user.jisyo'
    user_entries = 2048 if scenario in ('compact', 'idle') else 0
    if user_entries:
        user.write_text(';; okuri-ari entries.\n;; okuri-nasi entries.\n' + ''.join(
            'private' + str(i) + ' /保存候補' + str(i) + '/\n' for i in range(user_entries)), encoding='utf-8')
    identity = uuid.uuid4().hex
    name = r'\\.\pipe\EH-session-tail-' + identity
    settings = args.receipt['settings']
    env = dict(os.environ, DDSKK_PIPE_NAME=name,
        NATIVEIME_REGISTRY_KEY='Software\\NativeIME-test-session-tail-' + identity,
        LOCALAPPDATA=str(run), DDSKK_USER_JISYO=str(user),
        DDSKK_DICTIONARY_FILES=str(dictionary), DDSKK_SKKSERV_ENABLE='0',
        NELISP_IME_ENGINE='ddskk', DDSKK_ENGINE_DEBUG='1',
        DDSKK_ENGINE_COLD_PREPARE='1', DDSKK_HOST_LOG=str(run / 'host.log'),
        DDSKK_ENGINE_IDLE_GC_MS='300' if scenario == 'idle' else '10000')
    if settings.get('HostPolicyExecutable'):
        env.update(DDSKK_HOST_POLICY_EXECUTABLE=settings['HostPolicyExecutable'],
                   DDSKK_HOST_BUNDLE_MANIFEST=settings['HostPolicyBundleManifest'])
        for group in ('SOURCES', 'CACHE', 'RESTART', 'PUBLICATION', 'LEARNING'):
            env['DDSKK_HOST_POLICY_' + group] = '1'
    job, process, pipe, peer, child_handle = T.Job(), None, None, None, None
    rows, checks, memory = [], [], []
    result = dict(scenario=scenario, normal_gc_enabled=True, user_entries=user_entries,
                  fixture_sha256=sha(dictionary), passed=False,
                  component_receipt_sha256=sha(args.components),
                  component_identities=[item for item in args.receipt['components']
                                        if item['component'] in ('EngineHost', 'EngineExecutable')])
    record_file = (run / 'protocol.jsonl').open('w', encoding='utf-8')
    record_lock = threading.Lock()
    def request(command, label='setup', target=None):
        began = time.perf_counter()
        reply = (target or pipe).request(command.encode('ascii')).decode('utf-8').strip()
        end = time.perf_counter()
        row = dict(request=command, label=label, start=began, end=end, ms=(end-began)*1000,
                   reply_sha256=hashlib.sha256(reply.encode()).hexdigest(), reply_bytes=len(reply.encode()),
                   reply_preview=reply[:140])
        with record_lock:
            rows.append(row)
            record_file.write(json.dumps(row) + '\n')
            record_file.flush()
        assert not reply.startswith('ERR'), (command, reply)
        return reply
    def check(label, condition=True):
        checks.append(dict(name=label, passed=bool(condition)))
        assert condition, label
    def convert(session, keys='Kana', label='convert'):
        return request('SESSION ' + session + ' CONTROL CONVERT-KEYS ' + ','.join(str(ord(c)) for c in keys), label)
    def no_registration(session):
        check('no registration ' + session, request('SESSION ' + session + ' REGISTRATION-LEARNING') == 'OK NONE')
    def overlap(command, label):
        with concurrent.futures.ThreadPoolExecutor(max_workers=1) as pool:
            future = pool.submit(request, command, label, peer)
            time.sleep(.005)
            request('SESSION observer STATUS', label + '-status')
            reply = future.result(timeout=60)
        return reply
    try:
        process = job.spawn([settings['EngineHost'], settings['EngineExecutable'], settings['Repository']],
                            env, run / 'stderr.log')
        pipe = T.Pipe(name, timeout=90000)
        peer = T.Pipe(name, timeout=10000)
        request('STATUS')
        if settings.get('HostPolicyExecutable'):
            policy_log = (run / 'host.log').read_text(encoding='utf-8')
            assert 'executed=native-hp2' in policy_log and 'policy-ready' in policy_log
            assert 'reason=incompatible-bundle-image-or-protocol' not in policy_log
            check('native policy route ready with compatible bundle')
        pid = int(request('DIAG CHILD-PID').split()[1])
        result['child_pid'] = pid
        child_handle = T.api('OpenProcess', W.HANDLE, W.DWORD, W.BOOL, W.DWORD)(0x100000 | 0x1000, False, pid)
        assert child_handle
        memory.append(dict(stage='ready', **rss(pid)))
        initial = convert('semantic')
        verify_candidates(initial, normal)
        check('normal candidates and order')
        broken_failed = False
        try:
            verify_candidates(initial, ['CORRUPTED'] + normal[1:])
        except AssertionError:
            broken_failed = True
        check('semantic negative control rejects corrupted candidate', broken_failed)
        request('SESSION semantic CONTROL CONVERT')
        restored = request('SESSION semantic CONTROL PREVIOUS')
        check('previous restores first state', restored == initial)
        request('SESSION semantic CONTROL CANCEL')
        verify_candidates(convert('semantic', 'Sa'), ['差', '左'])
        check('commit expected candidate', request('SESSION semantic CONTROL COMMIT').split()[4] == scalar_hex('差'))
        check('committed candidate learned first', candidates(convert('semantic', 'Sa'))[0] == scalar_hex('差'))
        canceled = request('SESSION semantic CONTROL CANCEL')
        result['cancel_reply'] = canceled
        result['cancel_retains_candidate_marker'] = canceled.split()[4].startswith(scalar_hex('▼'))
        check('cancel deactivates candidate mode', canceled.startswith('STATE hiragana ') and canceled.split()[-2:] == ['-1', '-'])
        check('reset clears canceled session', request('SESSION semantic RESET').split()[4] == '-')
        no_registration('semantic')
        if scenario.startswith('replay-'):
            length = int(scenario.split('-')[1])
            keys = 'Ka' + 'ka' * (length - 1)
            expected = ['蚊', '科'] if length == 1 else ['長文' + str(length), '別候補' + str(length)]
            for _ in range(args.iterations):
                reply = convert('replay', keys, 'replay')
                verify_candidates(reply, expected)
                request('SESSION replay CONTROL CANCEL', 'cancel')
                request('SESSION observer STATUS', 'after-status')
            reply = overlap('SESSION replay CONTROL CONVERT-KEYS ' + ','.join(str(ord(c)) for c in keys), 'overlap-replay')
            verify_candidates(reply, expected)
            no_registration('replay')
        elif scenario.startswith('sessions-'):
            _, count, kind = scenario.split('-')
            count = int(count)
            expected = heavy if kind == 'heavy' else normal
            frozen = {}
            for i in range(count):
                session = 's' + str(i)
                reply = convert(session, 'Kou' if kind == 'heavy' else 'Kana', 'populate')
                verify_candidates(reply, expected)
                frozen[session] = reply
            memory.append(dict(stage='populated', **rss(pid)))
            for i in range(max(args.iterations, 40)):
                session = 's' + str(i % count)
                check('state survives session switch', request('SESSION ' + session + ' STATUS', 'switch-status') == frozen[session])
            for _ in range(10):
                check('same session state', request('SESSION s0 STATUS', 'same-status') == frozen['s0'])
            if kind == 'heavy':
                for _ in range(3):
                    check('explicit gc', overlap('GC', 'explicit-gc') == 'OK GC')
                check('state survives collections', request('SESSION s0 STATUS') == frozen['s0'])
            no_registration('s0')
        elif scenario == 'repeat':
            for _ in range(400):
                verify_candidates(convert('repeat', label='repeat-convert'), normal)
                request('SESSION repeat CONTROL CANCEL', 'repeat-cancel')
                request('SESSION observer STATUS', 'repeat-status')
            no_registration('repeat')
        elif scenario in ('compact', 'idle'):
            for _ in range(12):
                check('learn expected first candidate', candidates(convert('learn'))[0] == scalar_hex(normal[0]))
                request('SESSION learn CONTROL COMMIT', 'learn-commit')
            request('SESSION learn RESET')
            no_registration('learn')
            memory.append(dict(stage='learned', **rss(pid)))
            result['maintenance_files_before'] = {
                path.name: dict(bytes=path.stat().st_size, sha256=sha(path))
                for path in run.glob('user.jisyo*') if path.is_file()}
            if scenario == 'compact':
                check('real compact', overlap('COMPACT', 'compact') == 'OK COMPACT')
                check('compact no-op', request('COMPACT', 'compact-noop') == 'OK COMPACT NOOP')
            else:
                host_log = run / 'host.log'
                before = host_log.read_text(errors='replace').count('collection reason=idle')
                deadline = time.monotonic() + 5
                while time.monotonic() < deadline:
                    if host_log.read_text(errors='replace').count('collection reason=idle') > before:
                        break
                    time.sleep(.001)
                else:
                    raise AssertionError('idle collection log not observed')
                request('SESSION observer STATUS', 'idle-overlap-status')
                check('idle compacted journal', request('COMPACT', 'after-idle-compact') == 'OK COMPACT NOOP')
            check('maintenance preserves learned first candidate', candidates(convert('after-maintenance'))[0] == scalar_hex(normal[0]))
            request('SESSION after-maintenance CONTROL CANCEL')
        else:
            raise ValueError(scenario)
        memory.append(dict(stage='finished', **rss(pid)))
        request('SHUTDOWN')
        process.wait(timeout=10)
        check('clean host exit', process.returncode == 0)
        result['passed'] = True
    except Exception as error:
        result['error'] = repr(error)
        raise
    finally:
        for client in (pipe, peer):
            if client:
                client.close()
        job.close()
        if process:
            process.wait(timeout=10)
        if child_handle:
            result['child_process_signaled'] = T.wait(child_handle, 10000) == 0
            T.close(child_handle)
        record_file.close()
        labels = sorted({row['label'] for row in rows if row['label'] != 'setup'})
        result.update(checks=checks, checked=len(checks), requests=len(rows), memory=memory,
                      timings={label: summary([row['ms'] for row in rows if row['label'] == label]) for label in labels},
                      host_pid=process.pid if process else None,
                      owned_process_reaped=process is not None and process.poll() is not None,
                      exit_code=process.returncode if process else None,
                      protocol_sha256=sha(run / 'protocol.jsonl'),
                      idle_collection_log_count=(run / 'host.log').read_text(errors='replace').count('collection reason=idle') if (run / 'host.log').exists() else 0)
        result['log_sha256'] = {path.name: sha(path) for path in (run / 'host.log', run / 'stderr.log') if path.exists()}
        (run / 'result.json').write_text(json.dumps(result, indent=2), encoding='utf-8')
    assert result['owned_process_reaped'] and result.get('child_process_signaled'), 'owned process cleanup failed'
    print(json.dumps({key: result[key] for key in ('scenario', 'passed', 'checked', 'requests', 'timings', 'owned_process_reaped')}), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--components', type=Path)
    parser.add_argument('--artifacts', type=Path)
    parser.add_argument('--scenario', action='append')
    parser.add_argument('--verify-cancel', type=Path,
                        help='Require empty text after genuine cancel; observed retained marker must fail.')
    parser.add_argument('--iterations', type=int, default=8)
    args = parser.parse_args()
    if args.verify_cancel:
        receipt = json.loads(args.verify_cancel.read_text(encoding='utf-8'))
        reply = receipt['cancel_reply']
        valid = reply.startswith('STATE hiragana ') and reply.split()[4] == '-'
        print(('PASS' if valid else 'FAIL') + ' empty-text cancel checked=1 reply=' + reply)
        raise SystemExit(0 if valid else 1)
    assert args.components and args.artifacts and args.scenario, 'components, artifacts and scenario required'
    args.receipt = json.loads(args.components.read_text(encoding='utf-8-sig'))
    for component in args.receipt['components']:
        if component['component'] in ('EngineHost', 'EngineExecutable'):
            assert sha(Path(component['path'])) == component['sha256'], component['component']
    args.artifacts = args.artifacts.resolve()
    args.artifacts.mkdir(parents=True, exist_ok=True)
    for scenario in args.scenario:
        exercise(args, scenario)


if __name__ == '__main__':
    main()
