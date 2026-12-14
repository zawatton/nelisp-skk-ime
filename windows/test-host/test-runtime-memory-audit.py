"""Attribute startup memory using private runtimes and synthetic dictionaries."""
import argparse
import ctypes as C
from ctypes import wintypes as W
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import queue
import subprocess
import threading


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--components', type=Path, required=True)
    parser.add_argument('--artifacts', type=Path, required=True)
    args = parser.parse_args()
    receipt = json.loads(args.components.read_text(encoding='utf-8-sig'))
    runtime = Path(receipt['settings']['EngineExecutable'])
    repository = Path(receipt['settings']['Repository'])
    expected = next(x['sha256'] for x in receipt['components']
                    if x['component'] == 'EngineExecutable')
    assert hashlib.sha256(runtime.read_bytes()).hexdigest() == expected
    args.artifacts.mkdir(parents=True, exist_ok=False)
    root = args.artifacts.resolve()
    spec = importlib.util.spec_from_file_location('transport', Path(__file__).with_name('host-contracts.py'))
    transport = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(transport)

    class Memory(C.Structure):
        _fields_ = [('cb', W.DWORD), ('faults', W.DWORD),
                    *[(name, C.c_size_t) for name in (
                        'peak', 'resident', 'quota_peak_paged', 'quota_paged',
                        'quota_peak_nonpaged', 'quota_nonpaged', 'commit',
                        'peak_commit', 'private_commit')]]

    def memory(process):
        m = Memory(cb=C.sizeof(Memory))
        fn = C.WinDLL('psapi').GetProcessMemoryInfo
        fn.argtypes = [W.HANDLE, W.LPVOID, W.DWORD]
        fn.restype = W.BOOL
        assert fn(int(process._handle), C.byref(m), C.sizeof(m))
        result = {name: getattr(m, name) for name in ('resident', 'private_commit', 'peak')}

        class Region(C.Structure):
            _fields_ = [('base', C.c_void_p), ('allocation', C.c_void_p),
                        ('allocation_protect', W.DWORD), ('partition', W.WORD),
                        ('size', C.c_size_t), ('state', W.DWORD),
                        ('protect', W.DWORD), ('type', W.DWORD)]

        assert C.sizeof(Region) == 48
        query = C.WinDLL('kernel32').VirtualQueryEx
        query.argtypes = [W.HANDLE, C.c_void_p, C.POINTER(Region), C.c_size_t]
        query.restype = C.c_size_t
        address, allocations, protections = 0, {}, {}
        while True:
            region = Region()
            if not query(int(process._handle), address, C.byref(region), C.sizeof(region)):
                break
            assert region.size > 0
            if region.state == 0x1000 and region.type == 0x20000:
                key = str(region.allocation)
                allocations[key] = allocations.get(key, 0) + region.size
                protections.setdefault(key, set()).add(region.protect)
            address = (region.base or 0) + region.size
        result['large_private_allocations'] = sorted(
            [dict(base=int(base), committed=size, protections=sorted(protections[base]))
             for base, size in allocations.items()
             if size >= 1024 * 1024], key=lambda x: -x['committed'])
        read = C.WinDLL('kernel32').ReadProcessMemory
        read.argtypes = [W.HANDLE, C.c_void_p, W.LPVOID, C.c_size_t, C.POINTER(C.c_size_t)]
        read.restype = W.BOOL
        for allocation in result['large_private_allocations']:
            header, received = C.create_string_buffer(1024), C.c_size_t()
            if read(int(process._handle), allocation['base'], header, 1024, C.byref(received)):
                allocation['header_words'] = [int.from_bytes(header.raw[i:i + 8], 'little')
                                              for i in (0, 8, 16, 24, 32, 216, 832)]
        return result

    env = dict(os.environ, LOCALAPPDATA=str(root), DDSKK_USER_JISYO=str(root / 'user.jisyo'),
               DDSKK_DICTIONARY_FILES=str(root / 'dictionary.utf8'), DDSKK_SKKSERV_ENABLE='0',
               DDSKK_ENGINE_COLD_PREPARE='1', NELISP_IME_ENGINE='ddskk')
    env.pop('DDSKK_HOST_POLICY_UNIT_ONLY', None)
    (root / 'dictionary.utf8').write_text(
        ';; okuri-ari entries.\n;; okuri-nasi entries.\nかな /仮名/哉/\n', encoding='utf-8')
    providers = ['../nelisp/src/nelisp-buffer.el', 'engine/skk-nelisp-compat.el',
                 'vendor/ddskk/skk-vars.el', 'vendor/ddskk/skk-macs.el',
                 'vendor/ddskk/skk-emacs.el', 'vendor/ddskk/skk.el',
                 'engine/skk-input-rules.el', 'engine/skk-ime-session.el',
                 'engine/skk-user-jisyo.el', 'engine/session-v2.el',
                 'engine/conversion-hot-path.el', 'engine/skk-local-conversion.el']
    source = (repository / 'engine/ddskk-engine.el').read_text(encoding='utf-8')
    for index, provider in enumerate(providers):
        original = '(load ' + json.dumps(provider) + ')'
        assert source.count(original) == 1, provider
        source = source.replace(original, original + '\n(audit-memory-checkpoint "provider-' +
                                str(index) + '")')
    compatibility = (repository / 'engine/skk-nelisp-compat.el').read_text(encoding='utf-8')
    start = compatibility.index("(when (and (fboundp 'advice-add)")
    end = compatibility.index('\n\n(declare-function', start)
    advice = compatibility[start:end]
    boundary = '(audit-memory-checkpoint "provider-0")'
    source = source.replace(boundary, boundary + '\n' + advice +
                            '\n(audit-memory-checkpoint "advice-provider")')
    instrumented = root / 'instrumented-engine.el'
    instrumented.write_text(source, encoding='utf-8')
    stages = [('bare', None), ('bare-gc', '(garbage-collect)'),
              ('policy-definitions', '(load "engine/host-policy.el")'),
              ('policy-gc', '(garbage-collect)'),
              ('engine-loaded', '(load ' + json.dumps(instrumented.as_posix()) + ')'),
              ('engine-gc', '(garbage-collect)'),
              ('cold-prepared', '(ddskk-engine-prepare-cold-conversion)'),
              ('cold-gc', '(garbage-collect)')]
    forms = ['(setq audit-memory-result nil)',
             '(defun audit-memory-checkpoint (name) '
             '(nelisp--write-stdout-bytes (concat "AUDIT " name " nil\\n")) '
             '(read-stdin-bytes 1))']
    for name, expression in stages:
        if expression:
            forms.append('(setq audit-memory-result ' + expression + ')')
        forms.append('(nelisp--write-stdout-bytes (concat "AUDIT ' + name + ' " '
                     '(prin1-to-string audit-memory-result) "\\n"))')
        forms.append('(read-stdin-bytes 1)')
    driver = root / 'stages.el'
    driver.write_text('\n'.join(forms) + '\n', encoding='utf-8')
    markers = []
    for name, _ in stages:
        if name == 'engine-loaded':
            for i in range(len(providers)):
                markers.append('AUDIT provider-' + str(i) + ' ')
                if i == 0:
                    markers.append('AUDIT advice-provider ')
        markers.append('AUDIT ' + name + ' ')
    cases = [('stages', ['--load', str(driver)],
              dict(env, DDSKK_HOST_POLICY_UNIT_ONLY='1'), markers),
             ('policy-server', ['--load', 'engine/host-policy.el'], env, ['HP2 READY'])]
    results = []
    for name, arguments, child_env, markers in cases:
        job = transport.Job()
        process = None
        row = dict(case=name, samples=[], closed=False)
        try:
            process = subprocess.Popen([str(runtime), *arguments], cwd=repository, env=child_env,
                                       stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                       stderr=(root / (name + '.stderr')).open('wb'),
                                       creationflags=0x08000004)
            assert transport.api('AssignProcessToJobObject', W.BOOL, W.HANDLE, W.HANDLE)(
                job.handle, int(process._handle))
            resume = C.WinDLL('ntdll').NtResumeProcess
            resume.argtypes, resume.restype = [W.HANDLE], W.LONG
            assert resume(int(process._handle)) == 0
            lines = queue.Queue()

            def reader():
                for line in process.stdout:
                    lines.put(line.decode('utf-8', 'replace').rstrip('\r\n'))
                lines.put(None)

            threading.Thread(target=reader, daemon=True).start()
            with (root / (name + '.stdout')).open('w', encoding='utf-8') as log:
                for marker in markers:
                    while True:
                        line = lines.get(timeout=60)
                        assert line is not None, (name, process.poll())
                        log.write(line + '\n'); log.flush()
                        if line.startswith(marker):
                            break
                    sample = dict(stage=marker.strip(), **memory(process))
                    row['samples'].append(sample)
                    print(name, {k: v for k, v in sample.items()
                                 if k != 'large_private_allocations'}, flush=True)
                    if name == 'stages':
                        process.stdin.write(b'x'); process.stdin.flush()
            if name == 'policy-server':
                frame = b'HP2Q' + b' ' * 11 + b'!!!"___\n'
                assert len(frame) == 23
                count = 0
                for target in (1, 128, 1024):
                    while count < target:
                        process.stdin.write(frame); process.stdin.flush()
                        reply = lines.get(timeout=10)
                        assert reply == 'HP2R' + ' ' * 11 + '  !', reply
                        count += 1
                    sample = dict(stage='policy-after-' + str(count), **memory(process))
                    row['samples'].append(sample)
                    print(name, {k: v for k, v in sample.items()
                                 if k != 'large_private_allocations'}, flush=True)
                row['request_reply_verified'] = True
                row['requests_verified'] = count
            process.stdin.close()
            assert process.wait(timeout=20) == 0
        finally:
            job.close()
            if process is not None:
                process.wait(timeout=20)
                row['closed'] = process.poll() is not None
            results.append(row)
            (root / 'receipt.json').write_text(json.dumps(dict(runtime_sha256=expected,
                providers=providers, results=results), indent=2), encoding='utf-8')
    assert len(results) == 2 and all(x['closed'] for x in results)


if __name__ == '__main__':
    main()
