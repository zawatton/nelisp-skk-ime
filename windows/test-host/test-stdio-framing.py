"""Focused, source-local stdio framing and private-host regression runner.

The direct suite loads only the production framing definitions, so changes need
no runtime rebuild or dictionary bootstrap. All cases use the supplied runtime.
The optional Windows host suite uses an isolated pipe and kill-on-close job.
"""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import time
import uuid

ROOT = Path(__file__).resolve().parents[2]
sys.dont_write_bytecode = True


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def transport_module():
    spec = importlib.util.spec_from_file_location(
        'framing_transport', Path(__file__).with_name('host-contracts.py'))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def framing_definitions(source):
    text = source.read_text(encoding='utf-8')
    start = text.find(';; Stdin framing:')
    if start < 0:
        start = text.index('(defun ddskk-engine-read-stdio-line ()')
    return text[start:text.index('(defun ddskk-engine-run-stdio ()')]


def direct_runtime(runtime, script, data, timeout, directory):
    """Run a bounded process; Windows assigns the suspended child to a job."""
    job = None
    flags = 0
    if os.name == 'nt':
        transport = transport_module()
        job = transport.Job()
        flags = 0x08000004
    process = subprocess.Popen([str(runtime), '--load', str(script)],
        cwd=directory, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
        stderr=subprocess.PIPE, creationflags=flags)
    try:
        if job:
            transport.C.set_last_error(0)
            assign = transport.api('AssignProcessToJobObject', transport.W.BOOL,
                                   transport.W.HANDLE, transport.W.HANDLE)
            if not assign(job.handle, int(process._handle)):
                raise transport.C.WinError(transport.C.get_last_error())
            resume = transport.C.WinDLL('ntdll').NtResumeProcess
            resume.argtypes, resume.restype = [transport.W.HANDLE], transport.W.LONG
            if resume(int(process._handle)) != 0:
                raise RuntimeError('resume failed')
        stdout, stderr = process.communicate(data, timeout=timeout)
        return process.returncode, stdout, stderr
    finally:
        if job:
            job.close()
        if process.poll() is None:
            process.kill()
        process.wait(timeout=10)


def run_direct(args, run):
    source = args.source or args.repository / 'engine/ddskk-engine-stdio.el'
    definitions = framing_definitions(source)
    limit = 32768
    provider_limit = 1024 * 1024
    long_line = ('1/' + '/'.join('漢字' * 13 + str(i) for i in range(256)) + '/').encode()
    cases = [
        ('single-line', b'HELLO 1\n', [b'HELLO 1', None], 8192),
        ('ascii', b'HELLO 1\nQUIT\n', [b'HELLO 1', b'QUIT', None], 8192),
        ('empty-crlf', b'\r\nSTATUS\r\n\n', [b'', b'STATUS', b'', None], 8192),
        ('multiple-lines', b'A\nB\nC\n', [b'A', b'B', b'C', None], 8192),
        ('utf8-one-byte', '漢😀かな\r\n次\n'.encode(),
         ['漢😀かな'.encode(), '次'.encode(), None], 1),
        ('utf8-boundary', b'x' * 8191 + '漢😀\n'.encode(),
         [b'x' * 8191 + '漢😀'.encode(), None], 8192),
        ('utf8-boundary-before', b'x' * 8190 + '漢😀\n'.encode(),
         [b'x' * 8190 + '漢😀'.encode(), None], 8192),
        ('utf8-boundary-after', b'x' * 8192 + '漢😀\n'.encode(),
         [b'x' * 8192 + '漢😀'.encode(), None], 8192),
        ('large-provider', long_line + b'\nSTATUS\n', [long_line, b'STATUS', None], 8192),
        ('exact-limit', b'x' * limit + b'\nSTATUS\n', [b'x' * limit, b'STATUS', None], 8192),
        ('exact-limit-crlf', b'x' * limit + b'\r\nSTATUS\n', [b'x' * limit, b'STATUS', None], 8192),
        ('oversize-resync', b'x' * (limit + 37) + b'\nSTATUS\n',
         [b'INVALID OVERSIZE', b'STATUS', None], 8192),
        ('oversize-crlf-resync', b'x' * (limit + 1) + b'\r\nSTATUS\r\n',
         [b'INVALID OVERSIZE', b'STATUS', None], 3),
        ('unterminated-eof', b'partial', [None, None], 8192),
        ('oversize-eof', b'x' * (limit + 1), [None, None], 8192),
        ('complete-then-eof', b'OK\npartial', [b'OK', None, None], 8192),
        ('command-limit', b'x' * 8192 + b'\nSTATUS\n', [b'x' * 8192, b'STATUS', None], 8192),
        ('command-limit-overflow', b'x' * 8193 + b'\nSTATUS\n',
         [b'INVALID OVERSIZE', b'STATUS', None], 8192),
        ('command-utf8-byte-limit', b'x' * 8190 + '漢\nSTATUS\n'.encode(),
         [b'INVALID OVERSIZE', b'STATUS', None], 8192),
        ('fragmented-medium', b'x' * limit + b'\nSTATUS\n',
         [b'x' * limit, b'STATUS', None], 1),
        ('provider-limit', b'x' * provider_limit + b'\nSTATUS\n',
         [b'x' * provider_limit, b'STATUS', None], 8192),
        ('provider-limit-crlf', b'x' * provider_limit + b'\r\nSTATUS\n',
         [b'x' * provider_limit, b'STATUS', None], 8192),
        ('provider-limit-overflow', b'x' * (provider_limit + 1) + b'\nSTATUS\n',
         [b'INVALID OVERSIZE', b'STATUS', None], 8192),
    ]
    records = []
    for name, data, expected, chunk_size in cases:
        script = run / (name + '.el')
        case_limit = 8192 if name.startswith('command-') else limit
        call = '(ddskk-engine-read-stdio-line)'
        if name.startswith('provider-'):
            call = '(ddskk-engine-read-stdio-line ddskk-engine-stdio-max-provider-line-bytes)'
        script.write_text(definitions + '\n'
            f'(setq ddskk-engine-stdio-max-command-line-bytes {case_limit})\n'
            f'(setq ddskk-engine-stdio-max-provider-line-bytes {provider_limit})\n'
            f'(setq ddskk-engine-stdio-read-chunk-bytes {chunk_size})\n'
            '(string-match "sentinel" "sentinel")\n'
            '(let ((framing-match-data (match-data)))\n'
            f'(dotimes (_ {len(expected)})\n'
            f'  (let ((line {call}))\n'
            '    (if line\n'
            '        (nelisp--write-stdout-bytes (concat "LINE " line "\\n"))\n'
            '      (nelisp--write-stdout-bytes "EOF\\n")))\n'
            '  (unless (equal framing-match-data (match-data))\n'
            '    (error "Stdio framing changed regexp match data"))))\n', encoding='utf-8')
        began = time.perf_counter()
        code, stdout, stderr = direct_runtime(args.runtime, script, data, args.timeout, args.repository)
        wanted = b''.join(b'EOF\n' if line is None else b'LINE ' + line + b'\n'
                          for line in expected)
        # The standalone --load entry prints the final form's return value.
        wanted += b'nil\n'
        passed = code == 0 and stdout == wanted
        (run / (name + '.stdout')).write_bytes(stdout)
        (run / (name + '.stderr')).write_bytes(stderr)
        records.append(dict(name=name, passed=passed, exit=code,
            input_bytes=len(data), expected_bytes=len(wanted), actual_bytes=len(stdout),
            elapsed_ms=(time.perf_counter() - began) * 1000,
            stdout_sha256=hashlib.sha256(stdout).hexdigest()))
    return dict(passed=all(row['passed'] for row in records), tests=len(records),
                passed_tests=sum(row['passed'] for row in records), cases=records,
                source_sha256=digest(source))


def run_host(args, run):
    transport = transport_module()
    identity = uuid.uuid4().hex
    name = r'\\.\pipe\EH-framing-' + identity
    dictionary = run / 'dictionary.utf8'
    short = ['x' + str(i).zfill(3) for i in range(512)]
    long = ['漢' * 25 + str(i).zfill(4) for i in range(256)]
    dictionary.write_text(';; okuri-ari entries.\n;; okuri-nasi entries.\n'
        + 'か /' + '/'.join(short) + '/\nき /' + '/'.join(long) + '/\n', encoding='utf-8')
    env = dict(os.environ, DDSKK_PIPE_NAME=name,
        NATIVEIME_REGISTRY_KEY='Software\\NativeIME-test-framing-' + identity,
        LOCALAPPDATA=str(run), DDSKK_USER_JISYO=str(run / 'user.jisyo'),
        DDSKK_DICTIONARY_FILES=str(dictionary), DDSKK_SKKSERV_ENABLE='0',
        NELISP_IME_ENGINE='ddskk', DDSKK_ENGINE_DEBUG='1',
        DDSKK_ENGINE_COLD_PREPARE='1', DDSKK_HOST_LOG=str(run / 'host.log'))
    job, pipe, process = transport.Job(), None, None
    records, cases = [], []
    passed = False
    try:
        process = job.spawn([str(args.host), str(args.runtime), str(args.repository)],
                            env, run / 'stderr.log')
        pipe = transport.Pipe(name, timeout=args.timeout * 1000)

        def request(command):
            began = time.perf_counter()
            reply = pipe.request(command.encode('ascii')).decode('utf-8').strip()
            records.append(dict(request=command, reply=reply,
                                ms=(time.perf_counter() - began) * 1000))
            return reply

        assert request('STATUS').startswith('STATE ')
        for label, key, candidates in [('short512', 97, short), ('long256', 105, long)]:
            reply = request('SESSION ' + label + ' CONTROL CONVERT-KEYS 75,' + str(key))
            state = request('SESSION ' + label + ' STATUS')
            received = len(reply.split()[7].split(',')) if reply.startswith('STATE candidate ') else 0
            ok = reply.startswith('STATE candidate ') and received == len(candidates) and state == reply
            cases.append(dict(name=label, passed=ok, received_candidates=received,
                              expected_candidates=len(candidates), status_matches=state == reply,
                              conversion_ms=records[-2]['ms'], status_ms=records[-1]['ms'],
                              provider_reply_bytes=len(('1/' + '/'.join(candidates) + '/\n').encode())))
        assert request('SHUTDOWN') == 'OK'
        pipe.close()
        pipe = None
        process.wait(timeout=10)
        passed = all(case['passed'] for case in cases) and process.returncode == 0
    finally:
        if pipe:
            pipe.close()
        job.close()
        if process:
            process.wait(timeout=10)
        (run / 'protocol.json').write_text(json.dumps(records, ensure_ascii=False, indent=2), encoding='utf-8')
    return dict(passed=passed, tests=len(cases), passed_tests=sum(c['passed'] for c in cases),
                cases=cases, owned_process_reaped=process.poll() is not None,
                host_sha256=digest(args.host))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('mode', choices=['direct', 'host'])
    parser.add_argument('--runtime', type=Path, required=True)
    parser.add_argument('--repository', type=Path, default=ROOT)
    parser.add_argument('--artifacts', type=Path, required=True)
    parser.add_argument('--host', type=Path)
    parser.add_argument('--source', type=Path, help='Saved pre-change stdio source for a negative control')
    parser.add_argument('--timeout', type=int, default=90)
    args = parser.parse_args()
    for name in ('runtime', 'repository', 'host', 'source'):
        value = getattr(args, name)
        if value:
            setattr(args, name, value.resolve())
    run = args.artifacts.resolve()
    run.mkdir(parents=True, exist_ok=False)
    receipt = dict(passed=False, runtime_sha256=digest(args.runtime), mode=args.mode)
    try:
        receipt.update(run_direct(args, run) if args.mode == 'direct' else run_host(args, run))
    finally:
        (run / 'result.json').write_text(json.dumps(receipt, indent=2) + '\n', encoding='utf-8')
    print(json.dumps({key: value for key, value in receipt.items() if key != 'cases'}))
    return 0 if receipt['passed'] else 1


if __name__ == '__main__':
    sys.exit(main())
