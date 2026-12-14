"""Exercise bounded cache waits with an owned loopback-only dictionary server."""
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

sys.dont_write_bytecode = True
spec = importlib.util.spec_from_file_location('transport', Path(__file__).with_name('host-contracts.py'))
transport = importlib.util.module_from_spec(spec)
spec.loader.exec_module(transport)


def main():
    parser = argparse.ArgumentParser()
    for field in ('runtime', 'host', 'repository', 'artifacts'):
        parser.add_argument('--' + field, type=Path, required=True)
    args = parser.parse_args()
    run = args.artifacts.resolve()
    run.mkdir(parents=True, exist_ok=False)
    listener = socket.socket()
    listener.bind(('127.0.0.1', 0))
    listener.listen(32)
    listener.settimeout(.1)
    stop, accepted = threading.Event(), threading.Event()

    def serve():
        while not stop.is_set():
            try:
                connection, _ = listener.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            with connection:
                connection.settimeout(.3)
                try:
                    connection.recv(4096)
                    accepted.set()
                    if not stop.wait(.13):
                        connection.sendall('1/待/\n'.encode('utf-8'))
                except OSError:
                    pass

    server = threading.Thread(target=serve, daemon=True)
    server.start()
    identity = uuid.uuid4().hex
    name = r'\\.\pipe\EH-wait-' + identity
    env = dict(os.environ, DDSKK_PIPE_NAME=name,
               NATIVEIME_REGISTRY_KEY='Software\\NativeIME-test-wait-' + identity,
               LOCALAPPDATA=str(run), DDSKK_USER_JISYO=str(run / 'user.jisyo'),
               DDSKK_DICTIONARY_FILES='', DDSKK_SKKSERV_ENABLE='1',
               DDSKK_SKKSERV_HOST='127.0.0.1', DDSKK_SKKSERV_PORT=str(listener.getsockname()[1]),
               NELISP_IME_ENGINE='ddskk', DDSKK_HOST_LOG=str(run / 'host.log'))
    job, pipes, process = transport.Job(), [], None
    records = []
    try:
        process = job.spawn([str(args.host.resolve()), str(args.runtime.resolve()),
                            str(args.repository.resolve())], env, run / 'stderr.log')
        control = transport.Pipe(name, timeout=90000)
        pipes.append(control)

        def request(pipe, command):
            started = time.perf_counter()
            reply = pipe.request(command.encode('ascii')).decode('utf-8').strip()
            elapsed = (time.perf_counter() - started) * 1000
            records.append(dict(command=command, reply=reply, ms=elapsed))
            return reply, elapsed

        assert request(control, 'STATUS')[0].startswith('STATE ')
        waits = [transport.Pipe(name) for _ in range(8)]
        pipes.extend(waits)
        barrier = threading.Barrier(9)

        def waiting(pipe):
            barrier.wait()
            return request(pipe, 'LOCAL SERVER-WAIT 00304b00306a -')

        with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
            futures = [pool.submit(waiting, pipe) for pipe in waits]
            barrier.wait()
            assert accepted.wait(1), 'private query not received'
            time.sleep(.03)
            overflow, overflow_ms = request(control, 'LOCAL SERVER-WAIT 00304b00306a -')
            assert overflow == 'SERVER PENDING', (overflow, overflow_ms)
            assert overflow_ms < 100, overflow_ms
            status, status_ms = request(control, 'STATUS')
            assert status.startswith('STATE ') and status_ms < 100, (status, status_ms)
            for future in futures:
                reply, elapsed = future.result(timeout=3)
                assert reply == 'SERVER 1/待/' and elapsed < 1500, (reply, elapsed)
        cached, cached_ms = request(control, 'LOCAL SERVER-WAIT 00304b00306a -')
        assert cached == 'SERVER 1/待/' and cached_ms < 100, (cached, cached_ms)
        # Queue more than one wait deadline of serialized external work.
        for index in range(16):
            assert request(control, f'LOCAL SERVER {0x304b:06x}{0x3041 + index:06x} -')[0] == 'SERVER PENDING'
        deadline, deadline_ms = request(control, 'LOCAL SERVER-WAIT 00304b003050 -')
        assert deadline == 'SERVER PENDING' and 1400 <= deadline_ms < 1800, (deadline, deadline_ms)
        # A closed client never receives a stale reply. Shutdown wakes pending
        # waits before child/maintenance joins, rather than paying 1500ms each.
        pending = transport.Pipe(name)
        pipes.append(pending)
        pending.transfer(b'LOCAL SERVER-WAIT 00304b00306c -')
        began = time.perf_counter()
        assert request(control, 'SHUTDOWN')[0] == 'OK'
        pending_reply = pending.transfer(timeout=3000)[0].decode().strip()
        assert pending_reply in ('SERVER 4', 'SERVER PENDING'), pending_reply
        process.wait(timeout=5)
        shutdown_ms = (time.perf_counter() - began) * 1000
        assert process.returncode == 0
        receipt = dict(passed=True, max_concurrent_waits=8, overflow_ms=overflow_ms,
                       ordinary_status_ms=status_ms, cached_ms=cached_ms,
                       wait_deadline_ms=deadline_ms, shutdown_ms=shutdown_ms,
                       private_pipe=name)
        (run / 'result.json').write_text(json.dumps(receipt, indent=2), encoding='utf-8')
        print(json.dumps(receipt))
    finally:
        for pipe in pipes:
            pipe.close()
        job.close()
        if process:
            process.wait(timeout=10)
        stop.set()
        listener.close()
        server.join(timeout=1)
        (run / 'protocol.json').write_text(json.dumps(records, ensure_ascii=False, indent=2), encoding='utf-8')


if __name__ == '__main__':
    main()
