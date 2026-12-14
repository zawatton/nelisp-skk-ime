"""Qualify persistent bundle selection through owned private production hosts."""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import re
import sys
import time
import uuid
import winreg

sys.dont_write_bytecode = True
spec = importlib.util.spec_from_file_location('bundle', Path(__file__).with_name('private-host-bundle.py'))
bundle = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bundle)
t = bundle.transport


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('bundle', 'runtime', 'state'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--cold-load-sleep-sec', type=int, default=45)
    args = parser.parse_args()
    for name in ('bundle', 'runtime', 'state'):
        setattr(args, name, getattr(args, name).resolve())
    args.key = 'Software\\NativeIME-test-persistent-' + uuid.uuid4().hex
    args.pipe = 'EH5-persistent-' + uuid.uuid4().hex
    args.persistent_policy = True
    fields = bundle.manifest(args.bundle, args.runtime)
    assert fields['schema'] == '2' and fields['mode'] == 'policy'
    checks = []
    def check(value, name):
        assert value, name
        checks.append(name)
    def selected_manifest(path):
        with winreg.CreateKey(winreg.HKEY_CURRENT_USER, args.key) as key:
            winreg.SetValueEx(key, 'HostPolicyExecutable', 0, winreg.REG_SZ, str(args.bundle / 'host-policy-native.exe'))
            winreg.SetValueEx(key, 'HostPolicyBundleManifest', 0, winreg.REG_SZ, str(path))
    deployment = bundle.Deployment(args)
    try:
        selected_manifest(args.bundle / 'bundle.manifest')
        deployment.start(args.bundle)
        log = (args.state / 'host.log').read_text('utf-8')
        check('bundle-compatible contract=engine-host-v1 ipc=HP2 schema=2' in log, 'registry-only schema2 qualification')
        check('executed=native-hp2' in log, 'registry-only native executable executed')
        check(deployment.request('ENGINE CURRENT') == b'ENGINE ddskk', 'conversion engine preserved')
        check(deployment.request('PRIVATE OWNER 1') == f'OWNER {deployment.host.pid}'.encode(), 'persistent private owner gate')
        # The normal stop path requires successful PRIVATE HANDOVER and drains
        # storage before waiting for the actual managed stack to disappear.
        deployment.stop()
        check(deployment.host is None, 'persistent handover drains and exits')
        # A different kernel object type forces the real CreateMutexW failure
        # branch. Only our own random namespace and job are involved.
        name = 'Local\\ddskk-engine-host-' + deployment.name.replace('\\', '_')
        semaphore = t.api('CreateSemaphoreW', t.W.HANDLE, t.W.LPVOID, t.W.LONG, t.W.LONG, t.W.LPCWSTR)(None, 0, 1, name)
        if not semaphore:
            raise t.C.WinError(t.C.get_last_error())
        env = dict(os.environ, DDSKK_PIPE_NAME=deployment.name, NATIVEIME_REGISTRY_KEY=args.key,
                   LOCALAPPDATA=str(args.state), DDSKK_USER_JISYO=str(args.state / 'user.jisyo'))
        env.pop('DDSKK_HOST_POLICY_EXECUTABLE', None)
        env.pop('DDSKK_HOST_BUNDLE_MANIFEST', None)
        try:
            process = deployment.job.spawn([str(args.bundle / 'ddskk-engine-host.exe'), str(args.runtime),
                                           str(args.bundle / 'repository')], env, args.state / 'singleton-error.log')
            check(process.wait(timeout=10) == 4, 'persistent manifest singleton failure closes host')
        finally:
            t.close(semaphore)
        # A missing persistent manifest fails managed policy qualification but
        # keeps the conversion engine and explicit private handover usable.
        selected_manifest(args.state / 'missing.manifest')
        log_path = args.state / 'host.log'
        before = log_path.stat().st_size
        env.update(DDSKK_HOST_LOG=str(log_path), DDSKK_SKKSERV_ENABLE='0', NELISP_IME_ENGINE='ddskk',
                   DDSKK_HOST_POLICY_SHADOW='1', DDSKK_HARNESS_DIAGNOSTICS='1')
        for kind in ('SOURCES', 'CACHE', 'RESTART', 'PUBLICATION', 'LEARNING'):
            env['DDSKK_HOST_POLICY_' + kind] = '1'
        deployment.host = deployment.job.spawn([str(args.bundle / 'ddskk-engine-host.exe'), str(args.runtime),
            str(args.bundle / 'repository')], env, args.state / 'fault-stderr.log')
        time.sleep(args.cold_load_sleep_sec)
        check(deployment.request('ENGINE CURRENT') == b'ENGINE ddskk', 'corrupt persistent bundle retains engine')
        log = log_path.read_bytes()[before:].decode('utf-8')
        check('policy-fallback native reason=incompatible-bundle-image-or-protocol' in log and 'policy-start pid=' not in log,
              'corrupt persistent bundle reports fallback without policy execution')
        deployment.stop()
        check(deployment.host is None, 'corrupt persistent bundle private handover preserved')
        (args.state / 'persistent-result.json').write_text(json.dumps(dict(checks=checks, count=len(checks)), indent=2) + '\n')
        print(f'PASS persistent policy checks={len(checks)} artifacts={args.state}', flush=True)
    finally:
        deployment.close()
        winreg.DeleteKey(winreg.HKEY_CURRENT_USER, args.key)


if __name__ == '__main__':
    main()
