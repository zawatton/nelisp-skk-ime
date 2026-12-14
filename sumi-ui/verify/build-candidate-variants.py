"""Relink isolated candidate variants with the same verified AOT objects."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--baseline-source', type=Path, required=True)
    parser.add_argument('--dependency-manifest', type=Path, required=True)
    parser.add_argument('--output-directory', type=Path, required=True)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[2]
    mingw = Path(os.environ.get('MINGW_BIN') or Path(shutil.which('gcc.exe')).parent)
    gcc, pkg = mingw / 'gcc.exe', mingw / 'pkg-config.exe'
    env = dict(os.environ, PATH=str(mingw) + os.pathsep + os.environ['PATH'],
               PKG_CONFIG_PATH=str(mingw.parent / 'lib/pkgconfig'))
    manifest = json.loads(args.dependency_manifest.read_text(encoding='utf-8'))
    dependencies = manifest['loaded_files'] + manifest['toolchain_runtime'] + manifest['aot_objects']
    for selected in (gcc, pkg):
        frozen = next(x for x in manifest['toolchain_runtime']
                      if Path(x['path']).name.lower() == selected.name.lower())
        if digest(selected) != frozen['sha256']:
            raise RuntimeError('Selected toolchain differs: ' + str(selected))

    def verify_dependencies():
        for entry in dependencies:
            if digest(entry['path']) != entry['sha256']:
                raise RuntimeError('Dependency changed: ' + entry['path'])

    verify_dependencies()
    fixed = root / 'sumi-ui/indicator/main.c'
    helper = fixed.with_name('candidate-profile.inc')
    baseline = args.baseline_source.resolve()
    if baseline.with_name('candidate-profile.inc').read_bytes() != helper.read_bytes():
        raise RuntimeError('Baseline/fixed instrumentation differs')

    def flags(option):
        value = subprocess.check_output([str(pkg), option, 'gtk4', 'pangocairo'],
                                        env=env, text=True)
        return [x.replace('/mingw64/', mingw.parent.as_posix() + '/')
                if x.startswith(('-I/mingw64/', '-L/mingw64/')) else x
                for x in shlex.split(value)]

    cflags, libs = flags('--cflags'), flags('--libs')
    objects = [x['path'] for x in manifest['aot_objects']]
    out = args.output_directory.resolve()
    out.mkdir(parents=True, exist_ok=True)
    commands, variants = [], []
    for name, source in [('baseline', baseline), ('fixed', fixed)]:
        obj, exe = out / (name + '.o'), out / (name + '.exe')
        commands.extend([
            [str(gcc), '-c', '-Wall', '-Wextra', str(source), *cflags,
             '-I', str(fixed.parent), '-o', str(obj)],
            [str(gcc), str(obj), *objects, *libs, '-ladvapi32', '-lshell32',
             '-lole32', '-luuid', '-mwindows', '-o', str(exe)],
        ])
        for command in commands[-2:]:
            subprocess.run(command, cwd=root, env=env, check=True)
        variants.append({'name': name, 'source': str(source), 'source_sha256': digest(source),
                         'profile_sha256': digest(helper), 'executable': str(exe),
                         'executable_sha256': digest(exe)})
    verify_dependencies()
    result = {'cwd': str(root), 'commands': commands, 'environment': {
        'MINGW_BIN': str(mingw), 'PKG_CONFIG_PATH': env['PKG_CONFIG_PATH']},
        'dependencies_unchanged_before_and_after': True, 'variants': variants,
        'dependency_manifest_sha256': digest(args.dependency_manifest)}
    (out / 'build-provenance.json').write_text(json.dumps(result, indent=2), encoding='utf-8')
    print('PASS candidate variants built; frozen dependencies unchanged before/after')


if __name__ == '__main__':
    main()
