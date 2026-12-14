"""Focused positive/negative controls for the learning audit's explicit route."""
import hashlib
import importlib.util
from pathlib import Path
import tempfile

spec = importlib.util.spec_from_file_location('learning', Path(__file__).with_name('test-learning-tail-audit.py'))
learning = importlib.util.module_from_spec(spec)
spec.loader.exec_module(learning)


def main():
    checks = 0
    def check(value):
        nonlocal checks
        assert value
        checks += 1
    def reject(body):
        nonlocal checks
        try:
            body()
        except (AssertionError, KeyError, FileNotFoundError):
            checks += 1
        else:
            raise AssertionError('invalid native route accepted')
    with tempfile.TemporaryDirectory(prefix='learning-policy-') as temporary:
        root = Path(temporary)
        executable, manifest = root / 'policy.exe', root / 'bundle.manifest'
        executable.write_bytes(b'private provenance fixture')
        manifest.write_text('private manifest fixture', encoding='utf-8')
        settings = dict(HostPolicyExecutable=str(executable), HostPolicyBundleManifest=str(manifest))
        provenance = [dict(component='HostPolicyExecutable', path=str(executable),
                           sha256=hashlib.sha256(executable.read_bytes()).hexdigest())]
        inputs = learning.native_policy_inputs(settings, provenance)
        check(inputs['policy_executable'] == executable.resolve())
        check(learning.native_policy_inputs({}, provenance) == {})
        reject(lambda: learning.native_policy_inputs(dict(HostPolicyExecutable=str(executable)), provenance))
        reject(lambda: learning.native_policy_inputs(settings, []))
        reject(lambda: learning.native_policy_inputs(settings, [dict(provenance[0], sha256='0' * 64)]))
        good = 'host=42 policy-start pid=4 executed=native-hp2\nhost=42 policy-ready startup_ms=1'
        check(learning.verify_native_policy_route(inputs, good, 42))
        check(not learning.verify_native_policy_route({}, '', 42))
        reject(lambda: learning.verify_native_policy_route(inputs, good.replace('native-hp2', 'interpreted'), 42))
        reject(lambda: learning.verify_native_policy_route(inputs, good, 43))
        reject(lambda: learning.verify_native_policy_route(inputs, good + '\nhost=42 policy-fallback native reason=incompatible-bundle-image-or-protocol', 42))
        host = learning.Host(dict(inputs, repository=root), root / 'private-state')
        check(host.env['DDSKK_HOST_POLICY_EXECUTABLE'] == str(executable.resolve()))
        check(host.env['DDSKK_HOST_BUNDLE_MANIFEST'] == str(manifest.resolve()))
        check(host.env['LOCALAPPDATA'] == str(root / 'private-state'))
        check(all(host.env['DDSKK_HOST_POLICY_' + group] == '1' for group in ('SOURCES','CACHE','RESTART','PUBLICATION','LEARNING')))
    print(f'PASS learning policy opt-in checks={checks} rejected_controls=6 processes_started=0')


if __name__ == '__main__':
    main()
