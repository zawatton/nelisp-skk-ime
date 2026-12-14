"""Transfer a real >1 MiB provider reply through a private native host.

Uses source-local engine files, an owned dictionary, unique pipe/registry keys,
and kill-on-close jobs. It never emits the oversized candidate as client state.
"""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import sys
import uuid

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location(
    'oversize_transport', Path(__file__).with_name('host-contracts.py'))
transport = importlib.util.module_from_spec(spec)
spec.loader.exec_module(transport)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('runtime', 'host', 'artifacts'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--repository', type=Path, default=ROOT)
    parser.add_argument('--timeout', type=int, default=90)
    args = parser.parse_args()
    run = args.artifacts.resolve()
    run.mkdir(parents=True, exist_ok=False)
    repository = args.repository.resolve()
    dictionary = run / 'dictionary.utf8'
    huge = '漢' * ((1024 * 1024) // 3 + 2048)
    dictionary.write_text(';; okuri-ari entries.\nきえr /' + huge + '/\nきu /' + huge + '/\n'
        ';; okuri-nasi entries.\nき /' + huge + '/\nか /蚊/科/\n', encoding='utf-8')
    provider_bytes = len(('1/' + huge + '/\n').encode())
    identity = uuid.uuid4().hex
    name = r'\\.\pipe\EH-provider-oversize-' + identity
    user = run / 'user.jisyo'
    env = dict(os.environ, DDSKK_PIPE_NAME=name,
        NATIVEIME_REGISTRY_KEY='Software\\NativeIME-test-oversize-' + identity,
        LOCALAPPDATA=str(run), DDSKK_USER_JISYO=str(user),
        DDSKK_DICTIONARY_FILES=str(dictionary), DDSKK_SKKSERV_ENABLE='0',
        NELISP_IME_ENGINE='ddskk', DDSKK_ENGINE_DEBUG='1',
        DDSKK_ENGINE_COLD_PREPARE='1', DDSKK_HOST_LOG=str(run / 'host.log'))
    records, checks = [], []
    job, pipe, process = transport.Job(), None, None
    passed = False
    error = None
    try:
        process = job.spawn([str(args.host.resolve()), str(args.runtime.resolve()), str(repository)],
                            env, run / 'stderr.log')
        pipe = transport.Pipe(name, timeout=args.timeout * 1000)

        def request(command):
            reply = pipe.request(command.encode('ascii')).decode('utf-8').strip()
            # A framing failure must not produce a huge STATE or artifact.
            assert len(reply) < 65536, ('unexpected client reply size', len(reply))
            records.append(dict(request=command, reply=reply))
            return reply

        def check(label, condition):
            checks.append(dict(name=label, passed=bool(condition)))
            assert condition, label

        check('ready', request('STATUS').startswith('STATE '))
        before_user = user.read_bytes() if user.exists() else None
        empty = request('SESSION ordinary RESET')
        request('SESSION ordinary KEY 75')
        preedit = request('SESSION ordinary KEY 105')
        check('ordinary preedit prepared', '0025bd00304d' in preedit)
        reply = request('SESSION ordinary CONTROL CONVERT')
        check('ordinary oversized provider explicit error', reply.startswith('ERR CONVERT')
              and 'DDSKK provider reply exceeds byte limit' in reply)
        check('ordinary status restored and aligned', request('SESSION ordinary STATUS') == preedit)
        check('ordinary registration absent', request('SESSION ordinary REGISTRATION-LEARNING') == 'OK NONE')
        check('ordinary reset usable', request('SESSION ordinary RESET') == empty)
        recovered = request('SESSION ordinary CONTROL CONVERT-KEYS 75,97')
        check('ordinary next valid conversion', recovered.startswith('STATE candidate ') and '00868a' in recovered)
        request('SESSION ordinary CONTROL CANCEL')
        request('SESSION ordinary RESET')

        request('SESSION atomic RESET')
        reply = request('SESSION atomic CONTROL CONVERT-KEYS 75,105')
        check('atomic oversized provider explicit error', reply.startswith('ERR CONVERT-KEYS')
              and 'DDSKK provider reply exceeds byte limit' in reply)
        check('atomic preedit restored and aligned', request('SESSION atomic STATUS') == preedit)
        check('atomic registration absent', request('SESSION atomic REGISTRATION-LEARNING') == 'OK NONE')
        check('atomic reset usable', request('SESSION atomic RESET') == empty)
        recovered = request('SESSION atomic CONTROL CONVERT-KEYS 75,97')
        check('atomic next valid conversion', recovered.startswith('STATE candidate ') and '00868a' in recovered)
        request('SESSION atomic CONTROL CANCEL')
        request('SESSION atomic RESET')

        def failed_key_case(label, prefix, final_key):
            request('SESSION ' + label + ' RESET')
            for char in prefix:
                before = request('SESSION ' + label + ' KEY ' + str(ord(char)))
            check(label + ' pre-final-key preedit', before.startswith('STATE ')
                  and not before.startswith(('STATE registration ', 'STATE candidate ')))
            reply = request('SESSION ' + label + ' KEY ' + str(final_key))
            check(label + ' explicit oversized provider error', reply.startswith('ERR KEY')
                  and 'DDSKK provider reply exceeds byte limit' in reply)
            check(label + ' exact pre-final-key state restored',
                  request('SESSION ' + label + ' STATUS') == before)
            check(label + ' no registration learning',
                  request('SESSION ' + label + ' REGISTRATION-LEARNING') == 'OK NONE')
            check(label + ' reset usable', request('SESSION ' + label + ' RESET') == empty)
            recovered = request('SESSION ' + label + ' CONTROL CONVERT-KEYS 75,97')
            check(label + ' next valid conversion', recovered.startswith('STATE candidate ')
                  and '00868a' in recovered)
            request('SESSION ' + label + ' CONTROL CANCEL')
            request('SESSION ' + label + ' RESET')

        failed_key_case('key-space', 'Ki', 32)
        failed_key_case('okuri-lower', 'KieR', ord('u'))
        failed_key_case('okuri-upper', 'Ki', ord('U'))

        after_user = user.read_bytes() if user.exists() else None
        check('no dictionary learning written', after_user == before_user)
        check('shutdown', request('SHUTDOWN') == 'OK')
        pipe.close()
        pipe = None
        process.wait(timeout=10)
        check('host clean exit', process.returncode == 0)
        passed = True
    except Exception as exc:
        error = str(exc)
    finally:
        if pipe:
            pipe.close()
        job.close()
        if process:
            process.wait(timeout=10)
        receipt = dict(passed=passed, checks=checks, tests=len(checks),
            passed_tests=sum(c['passed'] for c in checks), error=error,
            provider_reply_bytes=provider_bytes, requests=len(records),
            runtime_sha256=digest(args.runtime), host_sha256=digest(args.host),
            engine_sha256=digest(repository / 'engine/ddskk-engine.el'),
            session_sha256=digest(repository / 'engine/skk-ime-session.el'),
            stdio_sha256=digest(repository / 'engine/ddskk-engine-stdio.el'),
            runner_sha256=digest(Path(__file__)),
            owned_process_reaped=process is not None and process.poll() is not None)
        (run / 'result.json').write_text(json.dumps(receipt, indent=2) + '\n', encoding='utf-8')
        (run / 'protocol.json').write_text(json.dumps(records, indent=2) + '\n', encoding='utf-8')
    print(json.dumps({k: v for k, v in receipt.items() if k != 'checks'}))
    return 0 if passed else 1


if __name__ == '__main__':
    sys.exit(main())
