"""Private host regression and reproducible cold-conversion measurements.

All owned processes belong to a kill-on-close job. No live configuration or
dictionary is read or written. Baseline mode asserts an unsupported atomic
command is mutation-free. JSON receipts retain timings and component hashes.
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


def hexfield(value):
    return ''.join(f'{ord(char):06x}' for char in value)


def main():
    parser = argparse.ArgumentParser()
    for name in ('runtime', 'host', 'repository', 'artifacts'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--cold-prepare', choices=('0', '1'), default='1')
    parser.add_argument('--legacy', action='store_true')
    parser.add_argument('--legacy-engine', action='store_true')
    parser.add_argument('--legacy-host', action='store_true')
    parser.add_argument('--iterations', type=int, default=8)
    args = parser.parse_args()
    run = args.artifacts.resolve()
    run.mkdir(parents=True, exist_ok=False)
    identity = uuid.uuid4().hex
    name = r'\\.\pipe\EH-conversion-' + identity
    dictionary = run / 'fixture.utf8'
    dictionary.write_text(';; okuri-ari entries.\nきえr /消え/失え/\n'
                          ';; okuri-nasi entries.\nかな /仮名/哉/金/加奈/佳奈/香奈/\n', encoding='utf-8')
    env = dict(os.environ, DDSKK_PIPE_NAME=name,
               NATIVEIME_REGISTRY_KEY='Software\\NativeIME-test-conversion-' + identity,
               LOCALAPPDATA=str(run), DDSKK_USER_JISYO=str(run / 'user.jisyo'),
               DDSKK_DICTIONARY_FILES=str(dictionary), DDSKK_SKKSERV_ENABLE='0',
               NELISP_IME_ENGINE='ddskk', DDSKK_ENGINE_DEBUG='1',
               DDSKK_ENGINE_COLD_PREPARE=args.cold_prepare, DDSKK_HOST_LOG=str(run / 'host.log'))
    job, pipe, process = transport.Job(), None, None
    records, timings = [], {}
    passed = False
    started = time.perf_counter()
    try:
        process = job.spawn([str(args.host.resolve()), str(args.runtime.resolve()),
                             str(args.repository.resolve())], env, run / 'stderr.log')
        pipe = transport.Pipe(name, timeout=90000)

        def request(command, allow_error=False):
            began = time.perf_counter()
            reply = pipe.request(command.encode('ascii')).decode('utf-8').strip()
            elapsed = (time.perf_counter() - began) * 1000
            records.append(dict(request=command, reply=reply, ms=elapsed))
            if not allow_error:
                assert not reply.startswith('ERR'), (command, reply)
            return reply

        assert request('STATUS').startswith('STATE ')
        timings['startup_ready_ms'] = (time.perf_counter() - started) * 1000

        def convert(keys='Kana'):
            return request('SESSION fast CONTROL CONVERT-KEYS ' + ','.join(str(ord(char)) for char in keys))

        state = convert()
        timings['first_conversion_ms'] = records[-1]['ms']
        assert state.startswith('STATE candidate ') and hexfield('仮名') in state, state
        if args.legacy or args.legacy_engine:
            assert request('SESSION fast SELECT-CANDIDATE 5 SELECT', True) == 'ERR REQUEST'
            assert request('SESSION fast STATUS') == state
        else:
            # Compare the atomic path with genuine legacy controls, including
            # reverse traversal and repeated selection of the current item.
            selected = request('SESSION fast SELECT-CANDIDATE 5 SELECT')
            convert()
            for _ in range(5):
                stepped = request('SESSION fast CONTROL CONVERT')
            assert selected == stepped, (selected, stepped)
            selected = request('SESSION fast SELECT-CANDIDATE 2 SELECT')
            request('SESSION fast SELECT-CANDIDATE 5 SELECT')
            for _ in range(3):
                stepped = request('SESSION fast CONTROL PREVIOUS')
            assert selected == stepped
            assert request('SESSION fast SELECT-CANDIDATE 2 SELECT') == selected
            assert request('SESSION fast OPEN 2') == 'OK OPEN 2'
            assert request('SESSION fast V2 SELECT-CANDIDATE 2 SELECT') == selected
            for invalid in ('-1 SELECT', '256 SELECT', '6 SELECT', '01 SELECT', '1 INVALID', '1 SELECT extra'):
                assert request('SESSION fast SELECT-CANDIDATE ' + invalid, True) == 'ERR SELECT-CANDIDATE'
                assert request('SESSION fast STATUS') == selected
            request('SESSION fast CONTROL CANCEL')
            assert request('SESSION fast SELECT-CANDIDATE 0 COMMIT', True) == 'ERR SELECT-CANDIDATE'
            convert()
            committed = request('SESSION fast SELECT-CANDIDATE 5 COMMIT')
            assert committed == 'STATE hiragana 2 -1 ' + hexfield('香奈') + ' - -1 -', committed
            # The selected candidate becomes first through normal user learning.
            assert hexfield('香奈') in convert().split()[4]
            request('SESSION fast CONTROL CANCEL')
            okuri = convert('KieRu')
            assert okuri.startswith('STATE candidate '), okuri
            selected = request('SESSION fast SELECT-CANDIDATE 1 SELECT')
            assert hexfield('失える') in selected.split()[4], selected
            request('SESSION fast CONTROL CANCEL')
            assert request('SESSION fast RESET') == 'STATE hiragana 0 -1 - - -1 -'
        warm = []
        for _ in range(args.iterations):
            convert()
            warm.append(records[-1]['ms'])
            request('SESSION fast CONTROL CANCEL')
            request('SESSION fast RESET')
        timings['warm_conversion_ms'] = warm
        assert request('LOCAL SERVER ' + hexfield('かな') + ' -') == 'SERVER 4'
        legacy_host = args.legacy or args.legacy_host
        wait_reply = request('LOCAL SERVER-WAIT ' + hexfield('かな') + ' -', legacy_host)
        assert wait_reply in (('ERR REQUEST', 'ERR LOCAL') if legacy_host else ('SERVER 4',)), wait_reply
        timings['disabled_server_wait_ms'] = records[-1]['ms']
        request('SHUTDOWN')
        pipe.close()
        pipe = None
        process.wait(timeout=10)
        assert process.returncode == 0, process.returncode
        passed = True
    finally:
        if pipe:
            pipe.close()
        job.close()
        if process:
            process.wait(timeout=10)
        receipt = dict(passed=passed, timings=timings, cold_prepare=args.cold_prepare,
                       runtime_sha256=hashlib.sha256(args.runtime.read_bytes()).hexdigest(),
                       host_sha256=hashlib.sha256(args.host.read_bytes()).hexdigest(),
                       engine_sha256=hashlib.sha256((args.repository / 'engine/ddskk-engine.el').read_bytes()).hexdigest(),
                       repository=str(args.repository.resolve()), private_pipe=name, requests=len(records))
        (run / 'protocol.json').write_text(json.dumps(records, ensure_ascii=False, indent=2), encoding='utf-8')
        (run / 'result.json').write_text(json.dumps(receipt, indent=2), encoding='utf-8')
    print(json.dumps(receipt))


if __name__ == '__main__':
    main()
