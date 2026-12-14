"""Private genuine-DDSKK navigation parity and sequential before/after timings.

The runtime and host are explicit, immutable inputs. Each run uses a fresh
kill-on-close job, pipe, registry identity, user dictionary and local data path.
"""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import statistics
import sys
import time
import uuid

sys.dont_write_bytecode = True
spec = importlib.util.spec_from_file_location('transport', Path(__file__).with_name('host-contracts.py'))
transport = importlib.util.module_from_spec(spec)
spec.loader.exec_module(transport)


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser()
    for name in ('runtime', 'repository', 'artifacts'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--host', type=Path)
    parser.add_argument('--dictionary', type=Path)
    parser.add_argument('--baseline-engine', type=Path)
    parser.add_argument('--baseline-session', type=Path)
    parser.add_argument('--unit', action='store_true')
    parser.add_argument('--allow-legacy-snapshots', action='store_true')
    parser.add_argument('--iterations', type=int, default=5)
    args = parser.parse_args()
    run = args.artifacts.resolve()
    run.mkdir(parents=True, exist_ok=False)
    args.runtime = args.runtime.resolve()
    if args.host:
        args.host = args.host.resolve()
    args.repository = args.repository.resolve()
    if args.dictionary:
        args.dictionary = args.dictionary.resolve()
    if args.baseline_engine:
        # Generated disposable source fixture; provider framing stays identical.
        source = args.repository
        repository = run / 'repository'
        shutil.copytree(source / 'engine', repository / 'engine')
        shutil.copytree(source / 'vendor/ddskk', repository / 'vendor/ddskk',
                        ignore=shutil.ignore_patterns('.git'))
        dependency = run / 'nelisp/src'
        dependency.mkdir(parents=True)
        shutil.copy2(source.parent / 'nelisp/src/nelisp-buffer.el', dependency)
        engine = repository / 'engine/ddskk-engine.el'
        text = engine.read_text(encoding='utf-8')
        seed = args.baseline_engine.read_text(encoding='utf-8')
        start = '(defun ddskk-engine--select-candidate '
        end = '(defun ddskk-engine--dispatch-line-1 '
        text = text[:text.index(start)] + seed[seed.index(start):seed.index(end)] + text[text.index(end):]
        engine.write_text(text, encoding='utf-8')
        shutil.copy2(args.baseline_session, repository / 'engine/skk-ime-session.el')
        args.repository = repository
    identity = uuid.uuid4().hex
    name = r'\\.\pipe\EH-navigation-' + identity
    env = dict(os.environ, DDSKK_PIPE_NAME=name,
               NATIVEIME_REGISTRY_KEY='Software\\NativeIME-test-navigation-' + identity,
               LOCALAPPDATA=str(run), DDSKK_USER_JISYO=str(run / 'user.jisyo'),
               DDSKK_SKKSERV_ENABLE='0', NELISP_IME_ENGINE='ddskk', DDSKK_ENGINE_DEBUG='1',
               DDSKK_ENGINE_COLD_PREPARE='0', DDSKK_HOST_LOG=str(run / 'host.log'),
               DDSKK_DICTIONARY_FILES=str((args.dictionary or
                   args.repository / 'windows/test-host/data/behavior-jisyo.utf8').resolve()))
    if args.allow_legacy_snapshots:
        env['NAV_ALLOW_LEGACY_SNAPSHOTS'] = '1'
    else:
        env.pop('NAV_ALLOW_LEGACY_SNAPSHOTS', None)
    os.chdir(args.repository.resolve())
    job = transport.Job()
    process = pipe = None
    records, checks, passed = [], 0, False
    timings = {}
    receipt = dict(repository=str(args.repository.resolve()), runtime_sha256=sha(args.runtime),
                   engine_sha256=sha(args.repository / 'engine/ddskk-engine.el'),
                   session_sha256=sha(args.repository / 'engine/skk-ime-session.el'),
                   stdio_sha256=sha(args.repository / 'engine/ddskk-engine-stdio.el'))
    try:
        if args.unit:
            process = job.spawn([str(args.runtime.resolve()), '--load',
                'engine/test-candidate-navigation.el'], env, run / 'stdout.log')
            process.wait(timeout=150)
            text = (run / 'stdout.log').read_text(encoding='utf-8', errors='replace')
            import re
            match = re.search(r'PASS candidate navigation checks=(\d+)', text)
            assert process.returncode == 0 and match, text[-3000:]
            checks = int(match.group(1))
        else:
            assert args.host and args.dictionary
            receipt.update(host_sha256=sha(args.host), dictionary_sha256=sha(args.dictionary))
            process = job.spawn([str(args.host.resolve()), str(args.runtime.resolve()),
                                str(args.repository.resolve())], env, run / 'stderr.log')
            pipe = transport.Pipe(name, timeout=90000)

            def request(command, error=False):
                began = time.perf_counter()
                reply = pipe.request(command.encode('ascii')).decode('utf-8').strip()
                ms = (time.perf_counter() - began) * 1000
                records.append(dict(request=command, reply=reply, ms=ms))
                assert error or not reply.startswith('ERR'), (command, reply)
                return reply

            def check(value):
                nonlocal checks
                assert value
                checks += 1

            def convert(session='nav'):
                # CONVERT-KEYS explicitly invokes the genuine interpreter provider.
                return request('SESSION ' + session + ' CONTROL CONVERT-KEYS 75,111,117')

            request('STATUS')
            initial = convert()
            check(initial.startswith('STATE candidate '))
            candidates = initial.split()[-1]
            count = len(candidates.split(','))
            check(count == 239)
            reference = initial
            for _ in range(238):
                reference = request('SESSION nav CONTROL CONVERT')
            check(reference.split()[-2:] == ['238', candidates])
            request('SESSION nav CONTROL CANCEL')
            near, far, reverse = [], [], []
            for _ in range(args.iterations):
                check(convert() == initial)
                selected = request('SESSION nav SELECT-CANDIDATE 238 SELECT')
                far.append(records[-1]['ms'])
                check(selected == reference)
                selected = request('SESSION nav SELECT-CANDIDATE 0 SELECT')
                reverse.append(records[-1]['ms'])
                check(selected == initial)
                request('SESSION nav SELECT-CANDIDATE 1 SELECT')
                near.append(records[-1]['ms'])
                request('SESSION nav SELECT-CANDIDATE 0 SELECT')
            for invalid in ('-1 SELECT', '256 SELECT', '239 SELECT', '01 SELECT', '1 INVALID'):
                check(request('SESSION nav SELECT-CANDIDATE ' + invalid, True) == 'ERR SELECT-CANDIDATE')
                check(request('SESSION nav STATUS') == initial)
            # Another client owns its own live prefix while navigation is distant.
            request('SESSION other KEY 75')
            other = request('SESSION other STATUS')
            check(request('SESSION nav SELECT-CANDIDATE 238 SELECT') == reference)
            check(request('SESSION other STATUS') == other)
            quit = request('SESSION nav CONTROL QUIT')
            check(quit.startswith('STATE preedit '))
            check(request('SESSION nav CONTROL CANCEL').startswith('STATE hiragana '))
            request('SESSION nav RESET')
            check(convert() == initial)
            committed = request('SESSION nav SELECT-CANDIDATE 238 COMMIT')
            check(committed.startswith('STATE hiragana '))
            check(committed.split()[4] == reference.split()[4][6:])
            learned = convert()
            check(learned.split()[-1].split(',')[0] == candidates.split(',')[-1])
            request('SHUTDOWN')
            pipe.close()
            pipe = None
            process.wait(timeout=10)
            check(process.returncode == 0)
            timings = dict(near_ms=near, far_ms=far, reverse_ms=reverse,
                           near_median_ms=statistics.median(near),
                           far_median_ms=statistics.median(far),
                           reverse_median_ms=statistics.median(reverse))
        passed = True
    finally:
        if pipe:
            pipe.close()
        job.close()
        if process:
            process.wait(timeout=10)
        receipt.update(passed=passed, checks=checks, timings=timings,
                       owned_process_reaped=process is not None and process.poll() is not None,
                       exit_code=process.returncode if process else None)
        (run / 'result.json').write_text(json.dumps(receipt, indent=2), encoding='utf-8')
        (run / 'protocol.json').write_text(json.dumps(records, indent=2), encoding='utf-8')
    print(json.dumps(receipt))


if __name__ == '__main__':
    main()
