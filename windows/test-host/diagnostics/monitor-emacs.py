"""Bounded read-only Emacs PID probe; capture wait chains at start and on timeout.

Build the sibling CMake project to a dedicated output. This is a metadata
capture tool, not a hang detector or a product fix. It never kills the target;
subprocess timeouts terminate only this tool's own client/sampler children.
The observation window is at most 120 seconds; a final triggered capture may
take up to three additional seconds.
"""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import time


def invoke(command, timeout):
    started = time.monotonic()
    try:
        result = subprocess.run(command, capture_output=True, text=True,
                                encoding='utf-8', errors='replace', timeout=timeout)
        return dict(status='RETURNED', code=result.returncode, stdout=result.stdout,
                    elapsed_ms=(time.monotonic() - started) * 1000)
    except subprocess.TimeoutExpired:
        return dict(status='TIMEOUT', code=None, stdout='',
                    elapsed_ms=(time.monotonic() - started) * 1000)
    except OSError as error:
        return dict(status='UNKNOWN', code=None, stdout='', error=error.errno,
                    elapsed_ms=(time.monotonic() - started) * 1000)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('sampler', 'emacsclient', 'artifacts'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--pid', type=int, required=True)
    parser.add_argument('--server-file', required=True)
    parser.add_argument('--duration', type=float, default=30)
    parser.add_argument('--interval', type=float, default=2)
    args = parser.parse_args(argv)
    if not 0 < args.pid <= 0xffffffff or not 2 <= args.duration <= 120 or args.interval < 2:
        parser.error('PID must be positive; duration must be 2..120; interval must be at least 2')
    args.artifacts.mkdir(parents=True, exist_ok=False)
    sampler = str(args.sampler.resolve())
    client = str(args.emacsclient.resolve())
    began = time.monotonic()
    deadline = began + args.duration
    records = []
    captures = []
    verified = False
    unknown = False
    target_creation = None

    def capture(reason):
        nonlocal target_creation, unknown
        result = invoke([sampler, '--pid', str(args.pid)], 3)
        name = f'wait-chain-{len(captures):02d}.jsonl'
        output = result.pop('stdout')
        (args.artifacts / name).write_text(output, encoding='utf-8')
        headers = []
        try:
            headers = [row for line in output.splitlines()
                       if (row := json.loads(line)).get('identity_valid')]
        except (ValueError, TypeError):
            unknown = True
        same_process = False
        if headers:
            creation = headers[0]['creation_time']
            if target_creation is None:
                target_creation = creation
            same_process = creation == target_creation and headers[0]['pid'] == args.pid
            if not same_process:
                unknown = True
        captures.append(dict(reason=reason, file=name, identity_verified=verified and same_process, **result))

    while time.monotonic() < deadline:
        result = invoke([client, '--server-file', args.server_file, '--eval', '(emacs-pid)'],
                        min(3, deadline - time.monotonic()))
        output = result.pop('stdout').strip()
        if result['status'] == 'RETURNED' and result['code'] == 0 and output.isdecimal():
            observed_pid = int(output)
            result['status'] = 'HEALTHY' if observed_pid == args.pid else 'PID_MISMATCH'
            result['pid'] = observed_pid
            if observed_pid != args.pid:
                records.append(result)
                unknown = True
                break
            verified = True
        else:
            if result['status'] != 'TIMEOUT':
                result['status'] = 'UNKNOWN'
            unknown = True
        records.append(result)
        if len(records) == 1 or result['status'] == 'TIMEOUT':
            capture('start' if len(records) == 1 and result['status'] != 'TIMEOUT' else 'probe-timeout')
        time.sleep(max(0, min(args.interval, deadline - time.monotonic())))
    receipt = dict(schema=1, pid=args.pid, identity_verified=verified, probes=records, captures=captures,
                   duration_seconds=time.monotonic() - began, hang_verdict='UNDETERMINED',
                   sampler_sha256=hashlib.sha256(args.sampler.read_bytes()).hexdigest())
    (args.artifacts / 'receipt.json').write_text(json.dumps(receipt, indent=2), encoding='utf-8')
    print(json.dumps(dict(pid=args.pid, probes=len(records), captures=len(captures),
                          identity_verified=verified, hang_verdict='UNDETERMINED')))
    return 1 if unknown or any(c['status'] != 'RETURNED' or c['code'] != 0 for c in captures) else 0


if __name__ == '__main__':
    raise SystemExit(main())
