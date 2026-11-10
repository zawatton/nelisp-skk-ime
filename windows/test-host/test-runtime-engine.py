"""Check a runtime against an explicit engine snapshot in a private owned host.

Uses a kill-on-close job, isolated registry/data paths and a fixed test dictionary.
The request/reply receipt remains in the requested artifact directory.
"""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import sys
import time
import uuid

sys.dont_write_bytecode = True
spec = importlib.util.spec_from_file_location('transport', Path(__file__).with_name('host-contracts.py'))
transport = importlib.util.module_from_spec(spec)
spec.loader.exec_module(transport)


def main():
    parser = argparse.ArgumentParser()
    for name in ('runtime', 'host', 'repository', 'artifacts'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--timeout', type=int, default=120)
    args = parser.parse_args()
    run = args.artifacts.resolve()
    run.mkdir(parents=True, exist_ok=False)
    identity = uuid.uuid4().hex
    name = r'\\.\pipe\EH-runtime-' + identity
    env = dict(os.environ, DDSKK_PIPE_NAME=name,
               NATIVEIME_REGISTRY_KEY='Software\\NativeIME-test-runtime-' + identity,
               LOCALAPPDATA=str(run), DDSKK_USER_JISYO=str(run / 'user.jisyo'),
               DDSKK_DICTIONARY_FILES=str(transport.ROOT / 'windows/test-host/data/behavior-jisyo.utf8'),
               DDSKK_SKKSERV_ENABLE='0', NELISP_IME_ENGINE='ddskk', DDSKK_ENGINE_DEBUG='1',
               DDSKK_HOST_LOG=str(run / 'host.log'))
    job = transport.Job()
    pipe = None
    replies = []
    process = None
    passed = False
    try:
        process = job.spawn([str(args.host.resolve()), str(args.runtime.resolve()),
                             str(args.repository.resolve())], env, run / 'stderr.log')
        pipe = transport.Pipe(name, timeout=args.timeout * 1000)

        def request(command):
            pipe.transfer(command.encode('ascii'))
            parts = []
            while True:
                part, more = pipe.transfer(timeout=args.timeout * 1000)
                parts.append(part)
                if not more:
                    break
            reply = b''.join(parts).decode('utf-8').strip()
            replies.append({'request': command, 'reply': reply})
            if reply.startswith('ERR'):
                raise AssertionError((command, reply))
            return reply

        assert request('STATUS').startswith('STATE ')
        request('RESET')
        # Type a capitalized reading and request conversion through engine state.
        for key in (75, 97, 110, 97):
            request('KEY ' + str(key))
        conversion = request('CONTROL CONVERT')
        assert conversion.startswith('STATE candidate '), conversion
        # U+4EEE U+540D (kana/temporary name) is in the private dictionary.
        assert '004eee00540d' in conversion.lower(), conversion
        committed = request('CONTROL COMMIT')
        assert committed == 'STATE hiragana 2 -1 004eee00540d - -1 -', committed
        # A second session catches a detached prefix marker leaking into reset.
        request('RESET')
        for key in (75, 97, 110, 97):
            request('KEY ' + str(key))
        assert '004eee00540d' in request('CONTROL CONVERT').lower()
        assert request('CONTROL COMMIT') == committed
        request('SHUTDOWN')
        pipe.close()
        pipe = None
        process.wait(timeout=10)
        assert process.returncode == 0, process.returncode
        passed = True
        print('PASS private runtime readiness, kana conversion and commit: ' + str(run))
    finally:
        if pipe:
            pipe.close()
        job.close()
        if process:
            process.wait(timeout=10)
        (run / 'protocol.json').write_text(json.dumps(replies, ensure_ascii=False, indent=2), encoding='utf-8')
        receipt = {'passed': passed, 'runtime_sha256': hashlib.sha256(args.runtime.read_bytes()).hexdigest(),
                   'host_sha256': hashlib.sha256(args.host.read_bytes()).hexdigest(),
                   'repository': str(args.repository.resolve()), 'private_pipe': name,
                   'requests': len(replies)}
        (run / 'result.json').write_text(json.dumps(receipt, indent=2), encoding='utf-8')


if __name__ == '__main__':
    main()
