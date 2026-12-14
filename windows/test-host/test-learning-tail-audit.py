"""Read-only installed-host learning audit using private storage and transport."""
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
import re
import statistics
import sys
import time
import uuid

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('transport', Path(__file__).with_name('host-contracts.py'))
t = importlib.util.module_from_spec(spec)
spec.loader.exec_module(t)


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def native_policy_inputs(settings, provenance):
    """Select receipt-bound native policy only when explicitly requested."""
    if not settings.get('HostPolicyExecutable'):
        return {}
    executable = Path(settings['HostPolicyExecutable']).resolve(strict=True)
    manifest = Path(settings['HostPolicyBundleManifest']).resolve(strict=True)
    matching = [item for item in provenance if item['component'] == 'HostPolicyExecutable'
                and Path(item['path']).resolve() == executable and item['sha256'] == sha(executable)]
    assert len(matching) == 1, 'native policy selector lacks matching component provenance'
    return dict(policy_executable=executable, policy_manifest=manifest)


def verify_native_policy_route(inputs, log, pid):
    if not inputs.get('policy_executable'):
        return False
    # A prior generation's success cannot qualify a restarted host's route.
    current = '\n'.join(line for line in log.splitlines() if f'host={pid} ' in line)
    assert 'executed=native-hp2' in current and 'policy-ready' in current, 'native policy route not ready'
    assert 'reason=incompatible-bundle-image-or-protocol' not in current, 'native policy bundle rejected'
    return True


def scalar(text):
    return ''.join(f'{ord(c):06x}' for c in text)


def stats(values):
    ordered = sorted(values)
    return dict(n=len(values), p50=statistics.median(values),
                p95=ordered[max(0, math.ceil(.95 * len(values)) - 1)], max=max(values))


def verify(receipt):
    assert receipt['checks'] >= 18, 'no semantic coverage'
    assert receipt['all_processes_closed'], 'owned process leak'
    for case in receipt['cases']:
        if receipt.get('native_policy'):
            assert case['policy_route_verified_generations'] == 2, 'native policy restart route unverified'
        assert case['persisted_words'] == ['仮名', '加奈'], 'persistence or order mismatch'
        assert case['duplicate_ack_equal'] and case['restart_ack_equal'], 'duplicate receipt changed'
        assert case['final_row'] == 'かな /仮名/加奈/', 'candidate order mismatch'
        assert case['restart_candidates'][:2] == ['仮名', '加奈'], 'provider restart order mismatch'
        if case['scenario'] == 'backlog':
            assert case['blocked_before_release'], 'hold not reached'
            assert case['provider_accepted_during_hold'], 'provider acceptance waited for full checkpoint'
            assert case['unrelated_status_during_hold'] >= 3, 'no concurrent STATUS exercised'
    return True


class Host:
    def __init__(self, inputs, root):
        self.root, self.inputs = root, inputs
        self.root.mkdir(parents=True)
        self.dictionary = root / 'user.jisyo'
        self.hold = root / 'hold'
        self.name = r'\\.\pipe\LearningTailAudit-' + uuid.uuid4().hex
        self.env = dict(os.environ, DDSKK_PIPE_NAME=self.name,
            NATIVEIME_REGISTRY_KEY='Software\\NativeIME-test-LearningTail-' + uuid.uuid4().hex,
            LOCALAPPDATA=str(root), DDSKK_USER_JISYO=str(self.dictionary),
            DDSKK_DICTIONARY_FILES=str(inputs['repository'] / 'windows/test-host/data/behavior-jisyo.utf8'),
            DDSKK_SKKSERV_ENABLE='0', NELISP_IME_ENGINE='ddskk',
            DDSKK_HARNESS_DIAGNOSTICS='1', NATIVEIME_TEST_LOCAL_CONVERSION='1',
            DDSKK_HOST_DEBUG='1', DDSKK_HOST_LOG=str(root / 'host.log'),
            NATIVEIME_TEST_LEARNING_HOLD_FILE=str(self.hold),
            DDSKK_ENGINE_IDLE_GC_MS='600000', DDSKK_ENGINE_COLD_PREPARE='0')
        self.env.update({f'DDSKK_HOST_POLICY_{x}': '1' for x in ('SOURCES', 'CACHE', 'RESTART', 'PUBLICATION', 'LEARNING')})
        self.env['DDSKK_HOST_POLICY_SHADOW'] = '0'
        if inputs.get('policy_executable'):
            self.env.update(DDSKK_HOST_POLICY_EXECUTABLE=str(inputs['policy_executable']),
                            DDSKK_HOST_BUNDLE_MANIFEST=str(inputs['policy_manifest']))
        self.job = self.process = None
        self.clients = []
        self.generation = 0
        self.records = []
        self.closed = True

    def verify_policy_route(self):
        return verify_native_policy_route(self.inputs, (self.root / 'host.log').read_text('utf-8'), self.process.pid)

    def start(self):
        self.generation += 1
        self.job = t.Job()
        self.process = self.job.spawn([str(self.inputs['host']), str(self.inputs['runtime']),
                                      str(self.inputs['repository'])], self.env,
                                     self.root / f'stderr-{self.generation}.log')
        self.closed = False
        return self.pipe()

    def pipe(self):
        pipe = t.Pipe(self.name, timeout=90000)
        self.clients.append(pipe)
        return pipe

    def request(self, pipe, command, timeout=30000):
        before = time.perf_counter()
        pipe.transfer(command.encode('ascii'), timeout=timeout)
        parts = []
        while True:
            part, more = pipe.transfer(timeout=timeout)
            assert part, 'host closed response'
            parts.append(part)
            if not more:
                break
        response = b''.join(parts).decode('utf-8')
        elapsed = (time.perf_counter() - before) * 1000
        self.records.append(dict(command=command, response=response, ms=elapsed,
                                 generation=self.generation))
        assert not response.startswith('ERR'), (command, response)
        return response, elapsed

    def stop(self):
        for client in self.clients:
            client.close()
        self.clients.clear()
        self.hold.unlink(missing_ok=True)
        if self.job:
            # Capture every child process handle before closing the job so PID reuse
            # cannot make cleanup claim success for an unrelated replacement.
            handles = []
            log = self.root / 'host.log'
            if log.exists():
                for pid in set(map(int, re.findall(r'(?:child-start|policy-start) pid=(\d+)', log.read_text('utf-8', errors='replace')))):
                    handle = t.api('OpenProcess', W.HANDLE, W.DWORD, W.BOOL, W.DWORD)(0x100000, False, pid)
                    if handle:
                        handles.append(handle)
            self.job.close()
            self.process.wait(timeout=10)
            for handle in handles:
                try:
                    assert t.wait(handle, 10000) == 0, 'owned child survived job close'
                finally:
                    t.close(handle)
            self.closed = True
            self.job = None


def until(predicate, seconds=20):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if predicate():
            return
        time.sleep(.01)
    raise TimeoutError('private audit rendezvous')


def row(path):
    if not path.exists():
        return ''
    return next((x for x in path.read_text('utf-8').splitlines() if x.startswith('かな /')), '')


def candidates(response):
    assert response.startswith('STATE candidate '), response
    return [''.join(chr(int(word[i:i+6], 16)) for i in range(0, len(word), 6))
            for word in response.split()[-1].split(',')]


def case(inputs, out, size, scenario, iterations):
    h = Host(inputs, out / f'{size}-{scenario}')
    h.dictionary.write_text(';;; -*- coding: utf-8 -*-\n;; okuri-ari entries.\n;; okuri-nasi entries.\n'
        + 'かな /仮名/加奈/\n' + ''.join(f'あ{i:06d} /候補{i:06d}/\n' for i in range(size)), encoding='utf-8')
    receipt = dict(size=size, bytes=h.dictionary.stat().st_size, scenario=scenario,
                   policy_route_verified_generations=0)
    checks = 0
    native, provider, selected, status, overlap_conversion, native_replay = [], [], [], [], [], []
    identity = uuid.uuid4().hex
    last_ack = operation = None
    try:
        p = h.start()
        receipt['startup_first_status_ms'] = h.request(p, 'STATUS', timeout=120000)[1]
        if inputs.get('policy_executable'):
            receipt['policy_route_verified_generations'] += int(h.verify_policy_route())
        # Warm the same conversion/commit paths before collecting measured samples.
        h.request(p, 'SESSION warm CONTROL CONVERT-KEYS 75,97,110,97')
        h.request(p, 'SESSION warm CONTROL CANCEL')
        warm_identity = uuid.uuid4().hex
        h.request(p, f'LOCAL LEARN {warm_identity}.1 {scalar("かな")} {scalar("加奈")}')
        h.request(p, 'SESSION warm CONTROL CONVERT-KEYS 75,97,110,97')
        warmed, _ = h.request(p, 'SESSION warm CONTROL COMMIT')
        assert warmed.split()[4] == scalar('加奈')
        h.request(p, 'SESSION warm CONTROL CONVERT-KEYS 75,97,110,97')
        warmed, _ = h.request(p, 'SESSION warm SELECT-CANDIDATE 0 COMMIT')
        assert warmed.split()[4] == scalar('加奈')
        h.request(p, f'LOCAL LEARN {warm_identity}.2 {scalar("かな")} {scalar("仮名")}')
        checks += 2
        gc_reply, gc_ms = h.request(p, 'GC')
        assert gc_reply == 'OK GC'
        receipt['premeasure_gc_ms'] = gc_ms
        if scenario == 'normal':
            for i in range(iterations):
                operation = f'{identity}.{i+1}'
                command = f'LOCAL LEARN {operation} {scalar("かな")} {scalar("加奈" if i % 2 == 0 else "仮名")}'
                reply, elapsed = h.request(p, command)
                assert reply.startswith('ACK ' + operation + ' '), reply
                native.append(elapsed)
                converted, replay_ms = h.request(p, 'SESSION provider CONTROL CONVERT-KEYS 75,97,110,97')
                expected_word = '加奈' if i % 2 == 0 else '仮名'
                assert candidates(converted)[0] == expected_word, 'native learning did not replay into provider'
                native_replay.append(replay_ms)
                committed, elapsed = h.request(p, 'SESSION provider CONTROL COMMIT')
                assert committed.split()[4] == scalar(expected_word), committed
                provider.append(elapsed)
                h.request(p, 'SESSION select CONTROL CONVERT-KEYS 75,97,110,97')
                committed, elapsed = h.request(p, 'SESSION select SELECT-CANDIDATE 0 COMMIT')
                assert committed.startswith('STATE hiragana '), committed
                selected.append(elapsed)
                checks += 3
        else:
            h.hold.write_bytes(b'private learning audit')
            pending = h.pipe()
            operation = identity + '.1'
            command = f'LOCAL LEARN {operation} {scalar("かな")} {scalar("加奈")}'
            with concurrent.futures.ThreadPoolExecutor(max_workers=1) as pool:
                future = pool.submit(h.request, pending, command)
                until(lambda: 'LEARNING_IO held' in (h.root / 'stderr-1.log').read_text('utf-8', errors='replace'))
                receipt['blocked_before_release'] = not future.done()
                # Genuine provider producers enter the FIFO behind the blocked native
                # checkpoint but can acknowledge their durable small outbox independently.
                for i in range(iterations):
                    h.request(p, 'SESSION provider CONTROL CONVERT-KEYS 75,97,110,97')
                    committed, elapsed = h.request(p, 'SESSION provider CONTROL COMMIT')
                    assert committed.startswith('STATE hiragana ')
                    provider.append(elapsed)
                    h.request(p, 'SESSION select CONTROL CONVERT-KEYS 75,97,110,97')
                    committed, elapsed = h.request(p, 'SESSION select SELECT-CANDIDATE 0 COMMIT')
                    assert committed.startswith('STATE hiragana ')
                    selected.append(elapsed)
                    _, elapsed = h.request(p, 'STATUS')
                    status.append(elapsed)
                    _, elapsed = h.request(p, 'SESSION unrelated CONTROL CONVERT-KEYS 75,97,110,97')
                    overlap_conversion.append(elapsed)
                    h.request(p, 'SESSION unrelated CONTROL CANCEL')
                    checks += 4
                receipt['provider_accepted_during_hold'] = not future.done()
                receipt['unrelated_status_during_hold'] = len(status)
                h.hold.unlink()
                reply, elapsed = future.result(timeout=30)
                assert reply.startswith('ACK ' + operation + ' ')
                native.append(elapsed)
                receipt['backlog_native_ack_ms_includes_deliberate_hold'] = elapsed
                checks += 2
        # End with two native durable learnings so final order has an independent,
        # stable oracle regardless of provider session-cache refresh timing.
        for offset, word in enumerate(('加奈', '仮名'), start=iterations+10):
            operation = f'{identity}.{offset}'
            command = f'LOCAL LEARN {operation} {scalar("かな")} {scalar(word)}'
            last_ack, _ = h.request(p, command)
            assert last_ack.startswith('ACK ' + operation + ' ')
            checks += 1
        duplicate, _ = h.request(p, command)
        receipt['duplicate_ack_equal'] = duplicate == last_ack
        until(lambda: row(h.dictionary) == 'かな /仮名/加奈/')
        receipt['final_row'] = row(h.dictionary)
        receipt['persisted_words'] = receipt['final_row'].split(' /', 1)[1].strip('/').split('/')
        receipt['postmeasure_gc_ms'] = h.request(p, 'GC')[1]
        logs = (h.root / 'stderr-1.log').read_text('utf-8', errors='replace')
        seals = [float(x) for x in re.findall(r'LEARNING_OUTBOX append .* qpc_ms=([\d.]+) ok=1', logs)]
        receipt['producer_seal_ms'] = stats(seals) if seals else None
        receipt['native_ack_ms'] = stats(native)
        receipt['provider_control_commit_ms'] = stats(provider)
        receipt['provider_select_commit_ms'] = stats(selected)
        receipt['native_to_provider_conversion_ms'] = stats(native_replay) if native_replay else None
        receipt['overlap_status_ms'] = stats(status) if status else None
        receipt['overlap_conversion_ms'] = stats(overlap_conversion) if overlap_conversion else None
        receipt['checks'] = checks + 6
        h.stop()
        p = h.start()
        receipt['restart_first_status_ms'] = h.request(p, 'STATUS', timeout=120000)[1]
        if inputs.get('policy_executable'):
            receipt['policy_route_verified_generations'] += int(h.verify_policy_route())
        replay, elapsed = h.request(p, command)
        receipt['restart_ack_equal'] = replay == last_ack
        receipt['restart_replay_ack_ms'] = elapsed
        restart, elapsed = h.request(p, 'SESSION restart CONTROL CONVERT-KEYS 75,97,110,97')
        receipt['restart_candidates'] = candidates(restart)
        receipt['restart_provider_conversion_ms'] = elapsed
        h.request(p, 'SESSION restart CONTROL CANCEL')
        metadata = h.dictionary.read_text('utf-8')
        assert metadata.count(';; local-ack ' + identity + ' ') == 1, 'duplicate receipt metadata'
        receipt['checks'] += 3
        return receipt
    finally:
        h.stop()
        receipt['all_processes_closed'] = h.closed
        (h.root / 'requests.json').write_text(json.dumps(h.records, indent=2), encoding='utf-8')
        (h.root / 'case.json').write_text(json.dumps(receipt, indent=2), encoding='utf-8')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--installed-receipt', type=Path)
    parser.add_argument('--artifacts', type=Path)
    parser.add_argument('--sizes', default='20,20000')
    parser.add_argument('--iterations', type=int, default=8)
    parser.add_argument('--scenarios', default='normal,backlog')
    parser.add_argument('--verify', type=Path)
    parser.add_argument('--negative', choices=('candidate', 'receipt'))
    args = parser.parse_args()
    if args.verify:
        result = json.loads(args.verify.read_text('utf-8'))
        if args.negative == 'candidate':
            result['cases'][0]['restart_candidates'][0] = 'bad candidate'
        elif args.negative == 'receipt':
            result['cases'][0]['restart_ack_equal'] = False
        verify(result)
        print(f'PASS checked={result["checks"]} cases={len(result["cases"])}')
        return
    installed = json.loads(args.installed_receipt.read_text('utf-8'))
    mapping = {'EngineHost': 'host', 'EngineExecutable': 'runtime'}
    inputs = {'repository': Path(installed['settings']['Repository'])}
    provenance = []
    for component in installed['components']:
        path = Path(component['path'])
        actual = sha(path)
        assert actual == component['sha256'], 'installed component changed'
        provenance.append(dict(component=component['component'], path=str(path), sha256=actual))
        if component['component'] in mapping:
            inputs[mapping[component['component']]] = path
    inputs.update(native_policy_inputs(installed['settings'], provenance))
    args.artifacts = args.artifacts.resolve()
    args.artifacts.mkdir(parents=True, exist_ok=False)
    result = dict(provenance=provenance, repository=str(inputs['repository']),
                  source_sha256={str(p.relative_to(inputs['repository'])): sha(p) for p in
                    (inputs['repository'] / 'windows/host/learning_queue.h', inputs['repository'] / 'engine/skk-user-jisyo.el')},
                  cases=[], checks=0, all_processes_closed=False,
                  native_policy=bool(inputs.get('policy_executable')))
    if inputs.get('policy_manifest'):
        result['policy_bundle_manifest'] = dict(path=str(inputs['policy_manifest']), sha256=sha(inputs['policy_manifest']))
    for size in map(int, args.sizes.split(',')):
        for scenario in args.scenarios.split(','):
            current = case(inputs, args.artifacts, size, scenario, args.iterations)
            result['cases'].append(current)
            result['checks'] += current['checks']
    result['all_processes_closed'] = all(c['all_processes_closed'] for c in result['cases'])
    verify(result)
    (args.artifacts / 'receipt.json').write_text(json.dumps(result, indent=2), encoding='utf-8')
    print(f'PASS checked={result["checks"]} cases={len(result["cases"])} artifacts={args.artifacts}')


if __name__ == '__main__':
    main()
