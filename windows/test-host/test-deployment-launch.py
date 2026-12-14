"""Prove a persistent child cannot retain the deployment wrapper's output pipe."""
import ctypes as C
from ctypes import wintypes as W
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import time
import uuid

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('ownership', Path(__file__).with_name('host-test-process-guard.py'))
ownership = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ownership)


def main():
    run = ROOT / 'build/policy-deployment' / ('launch-' + uuid.uuid4().hex)
    run.mkdir(parents=True)
    repository = run / 'repository 空間'
    repository.mkdir()
    fake = run / 'fake runtime 測定.py'
    fake.write_text('''import json,os,sys,time
from pathlib import Path
Path(os.environ['LAUNCH_RESULT']).write_text(json.dumps(dict(pid=os.getpid(),argv=sys.argv,cwd=os.getcwd(),marker=os.environ['LAUNCH_MARKER'])),encoding='utf-8')
while not Path(os.environ['LAUNCH_STOP']).exists(): time.sleep(.01)
''', encoding='utf-8')
    source = ROOT / 'windows/scripts/deploy-live.ps1'
    wrapper = run / 'wrapper.ps1'
    wrapper.write_text('''param([string]$Source,[string]$Python,[string]$Fake,[string]$Repository,[switch]$Old)
$ErrorActionPreference='Stop'; $DryRun=$false
if ($Old) {
  function Start-EngineHost($HostExe,$NelispExe,$RepositoryDir) {
    $psi=[Diagnostics.ProcessStartInfo]::new(); $psi.FileName=$HostExe
    $psi.Arguments='"{0}" "{1}"' -f $NelispExe,$RepositoryDir
    $psi.WorkingDirectory=$RepositoryDir; $psi.UseShellExecute=$false; $psi.CreateNoWindow=$true
    [Diagnostics.Process]::Start($psi)
  }
} else {
  $tokens=$null; $errors=$null
  $ast=[Management.Automation.Language.Parser]::ParseFile($Source,[ref]$tokens,[ref]$errors)
  if ($errors.Count) { throw 'Source parse failed' }
  $definition=$ast.Find({param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'Start-EngineHost'},$true)
  . ([scriptblock]::Create($definition.Extent.Text))
}
$child=Start-EngineHost $Python $Fake $Repository
Write-Output ('WRAPPER FLUSHED pid='+$child.Id)
''', encoding='utf-8-sig')
    rows = []
    for old in (True, False):
        label = 'old' if old else 'new'
        result, stop = run / (label + '.json'), run / (label + '.stop')
        env = dict(os.environ, LAUNCH_RESULT=str(result), LAUNCH_STOP=str(stop), LAUNCH_MARKER='preserved marker')
        args = ['pwsh', '-NoProfile', '-File', str(wrapper), '-Source', str(source),
                '-Python', sys.executable, '-Fake', str(fake), '-Repository', str(repository)]
        if old:
            args.append('-Old')
        job = ownership.CommandJob()
        process = child = None
        try:
            process = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                       env=env, creationflags=0x08000004)
            if not ownership.api('AssignProcessToJobObject', W.BOOL, W.HANDLE, W.HANDLE)(job.handle, int(process._handle)):
                raise C.WinError(C.get_last_error())
            resume = C.WinDLL('ntdll').NtResumeProcess
            resume.argtypes, resume.restype = [W.HANDLE], W.LONG
            assert resume(int(process._handle)) == 0
            deadline = time.monotonic() + 8
            while not result.exists() and time.monotonic() < deadline:
                time.sleep(.01)
            assert result.exists(), 'fake child never started'
            data = json.loads(result.read_text(encoding='utf-8'))
            child = ownership.api('OpenProcess', W.HANDLE, W.DWORD, W.BOOL, W.DWORD)(0x100000 | 0x1000, False, data['pid'])
            assert child, 'cannot inspect owned fake child'
            member = W.BOOL()
            assert ownership.api('IsProcessInJob', W.BOOL, W.HANDLE, W.HANDLE, C.POINTER(W.BOOL))(child, job.handle, C.byref(member)) and member.value
            blocked = False
            try:
                output = process.communicate(timeout=3)[0]
            except subprocess.TimeoutExpired:
                blocked = True
            wrapper_exited = process.poll() == 0
            alive = ownership.api('WaitForSingleObject', W.DWORD, W.HANDLE, W.DWORD)(child, 0) == 258
            assert alive, 'fake child exited before wrapper assertion'
            assert data['argv'] == [str(fake), str(repository)], data
            assert Path(data['cwd']) == repository and data['marker'] == 'preserved marker'
            assert blocked == old, f'{label} output pipe behavior differs: blocked={blocked}'
            assert wrapper_exited, f'{label} wrapper itself did not exit successfully'
            if not old:
                assert b'WRAPPER FLUSHED' in output
                (run / 'new-wrapper.log').write_bytes(output)
                assert (run / 'new-wrapper.log').stat().st_size > 0
            stop.write_text('graceful exit', encoding='ascii')
            remaining = process.communicate(timeout=5)[0]
            if old:
                (run / 'old-wrapper-after-stop.log').write_bytes(remaining)
            assert ownership.api('WaitForSingleObject', W.DWORD, W.HANDLE, W.DWORD)(child, 5000) == 0
            rows.append(dict(route=label, output_blocked=blocked, wrapper_exited=wrapper_exited,
                             child_alive_after_wrapper=alive, unicode_arguments=True, environment_preserved=True))
        finally:
            if child:
                ownership.api('CloseHandle', W.BOOL, W.HANDLE)(child)
            job.close()
            if process:
                process.wait(timeout=5)
                if process.stdout:
                    process.stdout.close()
    (run / 'result.json').write_text(json.dumps(rows, indent=2) + '\n', encoding='utf-8')
    print(f'PASS detached deployment launch routes=2 old_pipe_hang_reproduced=1 new_wrapper_flushed=1 child_remained_alive=1 unicode_arguments=2 artifacts={run}', flush=True)


if __name__ == '__main__':
    main()
