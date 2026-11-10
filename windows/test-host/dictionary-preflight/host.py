"""Private genuine-provider preflight regression; seed hosts must fail isolation.

All processes use the existing kill-on-close Job and overlapped Pipe contracts.
The runtime and host are explicit inputs; no installed files are changed.
"""
import argparse
import concurrent.futures
import importlib.util
import json
import os
from pathlib import Path
import socket
import sys
import threading
import time
import uuid
import winreg

sys.dont_write_bytecode = True
spec = importlib.util.spec_from_file_location('transport', Path(__file__).parents[1] / 'host-contracts.py')
transport = importlib.util.module_from_spec(spec)
spec.loader.exec_module(transport)


def hexfield(value):
    return ''.join(f'{ord(char):06x}' for char in value)


def main():
    parser = argparse.ArgumentParser()
    for field in ('runtime', 'host', 'repository', 'artifacts', 'client'):
        parser.add_argument('--' + field, type=Path, required=True)
    args = parser.parse_args()
    run = args.artifacts.resolve()
    run.mkdir(parents=True, exist_ok=False)
    identity = uuid.uuid4().hex
    name = r'\\.\pipe\dictionary-preflight-' + identity
    registry = 'Software\\NativeIME-test-dictionary-' + identity
    listener = socket.socket()
    listener.bind(('127.0.0.1', 0))
    listener.listen(32)
    listener.settimeout(.1)
    stop, accepted = threading.Event(), threading.Event()
    delay, queries = [.35], []

    def reply(connection):
        with connection:
            connection.settimeout(.6)
            try:
                request = connection.recv(4096)
                if not request.startswith(b'1'):
                    return
                queries.append(request.decode('utf-8', errors='replace'))
                accepted.set()
                if not stop.wait(delay[0]):
                    connection.sendall('1/昨日;duplicate/外部/\n'.encode('utf-8'))
            except OSError:
                pass

    def serve():
        while not stop.is_set():
            try:
                connection, _ = listener.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            threading.Thread(target=reply, args=(connection,), daemon=True).start()

    server = threading.Thread(target=serve, daemon=True)
    server.start()
    dictionary = run / 'dictionary.utf8'
    readings = ['きのう', 'あした', 'きょう', 'ことし', 'ごご', 'げつよう', 'らいねん', 'おととい']
    dictionary.write_text(';; okuri-ari entries.\n;; okuri-nasi entries.\n' +
                          ''.join(reading + ' /昨日/内蔵/\n' for reading in sorted(readings)), encoding='utf-8')
    env = dict(os.environ, DDSKK_PIPE_NAME=name, NATIVEIME_REGISTRY_KEY=registry,
               LOCALAPPDATA=str(run), DDSKK_USER_JISYO=str(run / 'user.jisyo'),
               DDSKK_DICTIONARY_FILES=str(dictionary), DDSKK_SKKSERV_ENABLE='',
               DDSKK_SKKSERV_HOST='127.0.0.1', DDSKK_SKKSERV_PORT=str(listener.getsockname()[1]),
               DDSKK_SKKSERV_START_COMMAND='', NELISP_IME_ENGINE='ddskk',
               DDSKK_HOST_DEBUG='1', DDSKK_HOST_LOG=str(run / 'host.log'))
    with winreg.CreateKey(winreg.HKEY_CURRENT_USER, registry) as key:
        winreg.SetValueEx(key, 'SkkServEnable', 0, winreg.REG_DWORD, 1)
    job, pipes, children = transport.Job(), [], []
    records, timings = [], []
    checks = 0
    process = None
    passed = False

    def check(condition, label):
        nonlocal checks
        records.append({'check': label, 'passed': bool(condition)})
        assert condition, label
        checks += 1

    def connect():
        pipe = transport.Pipe(name, timeout=90000)
        pipes.append(pipe)
        return pipe

    def request(pipe, command):
        start = time.perf_counter()
        answer = pipe.request(command.encode('ascii')).decode().strip()
        ms = (time.perf_counter() - start) * 1000
        records.append({'request': command, 'reply': answer, 'ms': ms})
        return answer, ms

    def envelope(reading, command):
        return 'DICTIONARY-PREPARE ' + hexfield(reading) + ' ' + command

    def driver(tag, keys, reading, timeout=1500, prepare=False):
        path = run / (tag + '.json')
        child = job.spawn([str(args.client.resolve()), str(path), keys, reading,
                           '1', str(timeout), '1' if prepare else '0'], env, run / (tag + '.log'))
        children.append(child)
        return child, path

    try:
        process = job.spawn([str(args.host.resolve()), str(args.runtime.resolve()),
                            str(args.repository.resolve())], env, run / 'stderr.log')
        control = connect()
        check(request(control, 'STATUS')[0].startswith('STATE '), 'genuine provider ready')
        # Three cold cache keys pair the same forced provider work with an
        # unrelated interpreter request 20 ms after the private TCP query.
        for number, (keys, reading) in enumerate(zip(['Kinou', 'Ashita', 'Kyou'], readings)):
            accepted.clear()
            child, path = driver('slow-' + str(number), keys, reading, prepare=number == 1)
            check(accepted.wait(5), 'external query reached ' + reading)
            time.sleep(.02)
            status, status_ms = request(control, 'STATUS')
            metadata, metadata_ms = request(control, 'ENGINE CURRENT')
            child.wait(timeout=10)
            receipt = json.loads(path.read_text())
            receipt.update(statusMs=status_ms, metadataMs=metadata_ms, reading=reading)
            timings.append(receipt)
            check(child.returncode == 0 and receipt['candidateCount'] == 2, 'builtin candidates survive timeout')
            check(status.startswith('STATE ') and metadata == 'ENGINE ddskk', 'unrelated replies remain aligned')
            # The fixed threshold is the same for seed and patched hosts.
            check(status_ms < 60, 'interpreter isolation below 60 ms')

        # A ready source must still contribute its complete ordered union.
        delay[0] = .02
        child, path = driver('union', 'Kotoshi', 'ことし')
        child.wait(timeout=10)
        union = json.loads(path.read_text())
        candidates = union['raw'].split()[7].split(',')
        # Preserve the existing provider union, including its asymmetric
        # annotation handling when the earlier file spelling is unannotated.
        check(candidates == list(map(hexfield, ['昨日', '内蔵', '昨日;duplicate', '外部'])),
              'builtin/server ordered union preserves annotations')
        # Cache hits do not perform another TCP query.
        query_count = len(queries)
        child, path = driver('cached', 'Kotoshi', 'ことし')
        child.wait(timeout=10)
        check(json.loads(path.read_text())['raw'] == union['raw'] and len(queries) == query_count, 'warm cache exact union')

        for malformed in ('DICTIONARY-PREPARE - SESSION bad V2 SPACE 2',
                          envelope('ごご', 'SESSION bad V2 CONTROL COMMIT'),
                          'DICTIONARY-PREPARE ' + '00304b' * 257 + ' SESSION bad V2 SPACE 2'):
            check(request(control, malformed)[0] == 'DICTIONARY-REPLY ERR DICTIONARY PREPARE', 'invalid envelope rejected before mutation')

        # Cancellation during preflight must leave an existing session alone.
        delay[0] = .35
        check(request(control, 'SESSION cancel OPEN 2')[0] == 'OK OPEN 2', 'open cancellation oracle')
        initial = request(control, 'SESSION cancel V2 STATUS')[0]
        cancelled = connect()
        accepted.clear()
        cancelled.transfer(envelope('ごご', 'SESSION cancel V2 CONVERT-LIVE 2 71,111,103,111').encode())
        check(accepted.wait(2), 'cancel preflight reached TCP')
        cancelled.close()
        time.sleep(.25)
        check(request(control, 'SESSION cancel V2 STATUS')[0] == initial, 'disconnected preflight has no session mutation')

        # Eight sleepers use the existing cache bound. The ninth request
        # proceeds with ready sources, rather than waiting inside DDSKK.
        waiting = [connect() for _ in range(8)]
        for n, pipe in enumerate(waiting):
            check(request(pipe, f'SESSION bounded-{n} OPEN 2')[0] == 'OK OPEN 2', 'open bounded waiter')
        overflow = connect()
        request(overflow, 'SESSION overflow OPEN 2')
        barrier = threading.Barrier(9)
        accepted.clear()
        def sleeping(n):
            barrier.wait()
            return request(waiting[n], envelope('げつよう', f'SESSION bounded-{n} V2 CONVERT-LIVE 2 71,101,116,115,117,121,111,117'))
        with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
            futures = [pool.submit(sleeping, n) for n in range(8)]
            barrier.wait()
            check(accepted.wait(2), 'bounded waiter query reached TCP')
            time.sleep(.025)
            answer, ms = request(overflow, envelope('げつよう', 'SESSION overflow V2 CONVERT-LIVE 2 71,101,116,115,117,121,111,117'))
            check(answer.startswith('DICTIONARY-REPLY STATE candidate ') and ms < 60, 'ninth preflight does not sleep or block interpreter')
            check(all(f.result()[0].startswith('DICTIONARY-REPLY STATE candidate ') for f in futures), 'all bounded waiters complete aligned')

        # Change only this private registry generation while a wait is active.
        generation = connect()
        request(generation, 'SESSION generation OPEN 2')
        accepted.clear()
        generation.transfer(envelope('らいねん', 'SESSION generation V2 CONVERT-LIVE 2 82,97,105,110,101,110').encode())
        check(accepted.wait(2), 'generation query reached TCP')
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, registry, 0, winreg.KEY_SET_VALUE) as key:
            winreg.SetValueEx(key, 'SkkServEnable', 0, winreg.REG_DWORD, 0)
        request(control, 'LOCAL SERVER ' + hexfield('らいねん') + ' -')
        changed = generation.transfer()[0].decode()
        check(changed.startswith('DICTIONARY-REPLY STATE candidate ') and hexfield('外部') not in changed,
              'config generation discards obsolete reply without a second wait')
        check(request(control, 'STATUS')[0].startswith('STATE '), 'final stream synchronization')
        passed = True
    finally:
        for pipe in pipes:
            pipe.close()
        job.close()
        if process:
            process.wait(timeout=10)
        for child in children:
            child.wait(timeout=10)
        stop.set()
        listener.close()
        server.join(timeout=1)
        winreg.DeleteKey(winreg.HKEY_CURRENT_USER, registry)
        result = dict(passed=passed, checks=checks, timings=timings, queries=queries,
                      ownedProcessReaped=process is None or process.poll() is not None)
        (run / 'result.json').write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding='utf-8')
        (run / 'protocol.json').write_text(json.dumps(records, ensure_ascii=False, indent=2), encoding='utf-8')
        print(json.dumps(result, ensure_ascii=False))


if __name__ == '__main__':
    main()
