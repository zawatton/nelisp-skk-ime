# Private end-to-end test for windows/scripts/rollback-live.ps1 (graceful host rollback).
# Windows PowerShell 5.1 (needs Add-Type -OutputAssembly). Uses ONLY a private HKCU key
# (NativeIME-test-rb<id>), a unique private pipe/singleton and a tiny compiled fake host.
# It never touches HKCU:\Software\NativeIME, \\.\pipe\ddskk-ime-v1, services or other
# processes; the only processes it stops are test-owned fake hosts whose pid came from the
# test's own log and whose image lies inside the test's own temp directory.
# The real rollback-live.ps1 CLI is invoked as a child process; nothing is monkeypatched.
[CmdletBinding()]
param([string]$RollbackScript)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$psExe = Join-Path $PSHOME 'powershell.exe'
if (-not $RollbackScript) { $RollbackScript = Join-Path (Split-Path -Parent $MyInvocation.MyCommand.Path) '..\scripts\rollback-live.ps1' }
$RollbackScript = (Resolve-Path -LiteralPath $RollbackScript).Path
$tempRoot = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\')
$work = Join-Path $tempRoot ('ddskk-rbtest-' + [guid]::NewGuid().ToString('N').Substring(0, 10))
New-Item -ItemType Directory -Path $work | Out-Null
$testStart = Get-Date
$script:pass = 0; $script:fail = 0
function Check([string]$name, [bool]$cond) {
  if ($cond) { $script:pass++; Write-Host "PASS $name" } else { $script:fail++; Write-Host "FAIL $name" }
}
function Assert-OwnTemp([string]$path) {
  $full = [IO.Path]::GetFullPath($path)
  if (-not $full.StartsWith($work + '\', [StringComparison]::OrdinalIgnoreCase)) { throw "refusing to touch outside the test temp: $full" }
  $full
}

# ---------------- fake host (own compiled C#) ----------------
$source = @'
using System;
using System.Diagnostics;
using System.IO;
using System.IO.Pipes;
using System.Text;
using System.Threading;
public static class FakeHost {
  public static int Main(string[] args) {
    string repo = args.Length > 1 ? args[1] : ".";
    string log = Path.Combine(repo, "fake-host.log");
    string pipeFull = Environment.GetEnvironmentVariable("DDSKK_PIPE_NAME") ?? "";
    string key = Environment.GetEnvironmentVariable("NATIVEIME_REGISTRY_KEY") ?? "";
    string jisyo = Environment.GetEnvironmentVariable("DDSKK_USER_JISYO") ?? "<none>";
    if (!pipeFull.StartsWith(@"\\.\pipe\")) { File.AppendAllText(log, "NOPIPE\n"); return 4; }
    string pipe = pipeFull.Substring(9);
    Mutex m = new Mutex(false, "Local\\ddskk-engine-host-" + pipeFull.Replace('\\', '_'));
    bool got = false;
    try { got = m.WaitOne(0); } catch (AbandonedMutexException) { got = true; }
    if (!got) { File.AppendAllText(log, "SINGLETON-HELD\n"); return 5; }
    string image = Process.GetCurrentProcess().MainModule.FileName;
    string mode = "";
    string modeFile = Path.Combine(Path.GetDirectoryName(image), "fake-host.mode");
    if (File.Exists(modeFile)) mode = File.ReadAllText(modeFile).Trim();
    NamedPipeServerStream srv = new NamedPipeServerStream(pipe, PipeDirection.InOut, 1,
      PipeTransmissionMode.Message, PipeOptions.Asynchronous);
    File.AppendAllText(log, "READY pid=" + Process.GetCurrentProcess().Id + "|arg0=" + (args.Length > 0 ? args[0] : "") +
      "|arg1=" + repo + "|pipe=" + pipeFull + "|key=" + key + "|jisyo=" + jisyo + "|image=" + image + "\n");
    DateTime deadline = DateTime.UtcNow.AddSeconds(240);
    while (true) {
      IAsyncResult ar = srv.BeginWaitForConnection(null, null);
      while (!ar.AsyncWaitHandle.WaitOne(300)) { if (DateTime.UtcNow > deadline) return 3; }
      srv.EndWaitForConnection(ar);
      byte[] buf = new byte[4096];
      int n = srv.Read(buf, 0, buf.Length);
      if (n == 0) { srv.Disconnect(); continue; }
      string msg = Encoding.UTF8.GetString(buf, 0, n);
      File.AppendAllText(log, "GOT:" + msg.Replace("\n", "\\n") + "\n");
      string reply;
      bool quit = false;
      if (msg == "SHUTDOWN\n") { reply = mode == "badreply" ? "BAD\n" : "OK\n"; quit = true; }
      else if (msg == "STATUS\n") reply = "STATE ready\n";
      else reply = "ERR\n";
      byte[] r = Encoding.UTF8.GetBytes(reply);
      srv.Write(r, 0, r.Length); srv.Flush(); srv.WaitForPipeDrain();
      if (quit) { m.ReleaseMutex(); File.AppendAllText(log, "EXIT\n"); return 0; }
      srv.Disconnect();
    }
  }
}
'@
$fakeExe = Join-Path $work 'fake-host-build.exe'
Add-Type -TypeDefinition $source -OutputAssembly $fakeExe -OutputType ConsoleApplication -ReferencedAssemblies System.dll
Check 'fake host compiled' (Test-Path -LiteralPath $fakeExe -PathType Leaf)

# ---------------- helpers ----------------
function Get-RegSnapshot([string]$key) {
  $k = Get-Item -LiteralPath $key
  (@($k.GetValueNames() | Sort-Object | ForEach-Object { "$_=$($k.GetValueKind($_)):$($k.GetValue($_))" })) -join "`n"
}
function Get-RegValue([string]$key, [string]$name) {
  $k = Get-Item -LiteralPath $key
  if ($k.GetValueNames() -contains $name) { return [string]$k.GetValue($name) }
  return $null
}
function Get-HostLog([string]$repo) {
  $p = Join-Path $repo 'fake-host.log'
  if (Test-Path -LiteralPath $p) { Get-Content -LiteralPath $p -Raw } else { '' }
}
function Wait-Ready([string]$repo, [int]$ms = 20000) {
  $sw = [Diagnostics.Stopwatch]::StartNew()
  while ($sw.ElapsedMilliseconds -lt $ms) {
    if ((Get-HostLog $repo).Contains('READY ')) { return $true }
    Start-Sleep -Milliseconds 100
  }
  $false
}
function Get-Ready([string]$repo) {
  $m = [regex]::Match((Get-HostLog $repo), '(?m)^READY (.*)$')
  $h = @{}
  if ($m.Success) { foreach ($part in $m.Groups[1].Value -split '\|') { $kv = $part -split '=', 2; $h[$kv[0]] = $kv[1] } }
  $h
}

function New-Scenario([scriptblock]$ManifestEdit, [scriptblock]$RegistryEdit) {
  $id = [guid]::NewGuid().ToString('N').Substring(0, 10)
  $s = @{ Id = $id; Key = "HKCU:\Software\NativeIME-test-rb$id"; Pipe = "ddskk-rbtest-$id"; Dir = (Join-Path $work $id) }
  $s.RegPath = $s.Key.Substring('HKCU:\'.Length)
  New-Item -ItemType Directory -Path $s.Dir | Out-Null
  foreach ($role in 'old', 'new', 'other') {
    $d = Join-Path $s.Dir $role
    New-Item -ItemType Directory -Path (Join-Path $d 'repo') -Force | Out-Null
    Copy-Item -LiteralPath $fakeExe -Destination (Join-Path $d 'ddskk-engine-host.exe')
    foreach ($f in 'runtime.exe', 'core.dll', 'pol.exe', 'bundle.manifest') { Set-Content -LiteralPath (Join-Path $d $f) -Value "fixture $role $f" }
    $s[$role] = @{ Dir = $d; Host = (Join-Path $d 'ddskk-engine-host.exe'); Runtime = (Join-Path $d 'runtime.exe')
      Repo = (Join-Path $d 'repo'); Core = (Join-Path $d 'core.dll'); Pol = (Join-Path $d 'pol.exe'); Man = (Join-Path $d 'bundle.manifest') }
  }
  $o = $s.old; $n = $s.new
  $rows = @(
    @('EngineHost', $o.Host, $n.Host), @('EngineExecutable', $o.Runtime, $n.Runtime), @('Repository', $o.Repo, $n.Repo),
    @('HostPolicyExecutable', $o.Pol, $n.Pol), @('HostPolicyBundleManifest', $o.Man, $n.Man), @('CoreDll', $o.Core, $n.Core),
    @('PackageRoot', 'old-package-root', 'new-package-root'), @('QuailModule', $null, 'new-quail'),
    @('AppBackend', 'old-app-backend', 'new-app-backend'), @('AppModule', $null, 'new-app-module'))
  $comps = @(foreach ($r in $rows) { [pscustomobject]@{ component = $r[0]; path = $s.Key; name = $r[0]; old = $r[1]; new = $r[2] } })
  if ($ManifestEdit) { & $ManifestEdit $comps $s }
  New-Item -Path $s.Key -Force | Out-Null
  foreach ($c in $comps) {
    if ($c.path -ieq $s.Key -and $c.new) { New-ItemProperty -LiteralPath $s.Key -Name $c.name -Value $c.new -PropertyType String -Force | Out-Null }
  }
  New-ItemProperty -LiteralPath $s.Key -Name PublishState -Value 7 -PropertyType DWord -Force | Out-Null
  1..5 | ForEach-Object { New-ItemProperty -LiteralPath $s.Key -Name "NativePolicyFlag$_" -Value ($_ % 2) -PropertyType DWord -Force | Out-Null }
  if ($RegistryEdit) { & $RegistryEdit $s }
  $s.Manifest = Join-Path $s.Dir 'rollback.json'
  ([ordered]@{ schema = 1; created_at = (Get-Date).ToString('o'); components = $comps } | ConvertTo-Json -Depth 5) |
    Set-Content -LiteralPath $s.Manifest -Encoding UTF8
  $s.Before = Get-RegSnapshot $s.Key
  $s.NewProc = $null
  $s
}

function Start-NewHost($s, [string]$role = 'new') {
  $r = $s[$role]
  $saved = @{}
  foreach ($e in 'DDSKK_PIPE_NAME', 'NATIVEIME_REGISTRY_KEY') { $saved[$e] = [Environment]::GetEnvironmentVariable($e) }
  try {
    $env:DDSKK_PIPE_NAME = '\\.\pipe\' + $s.Pipe
    $env:NATIVEIME_REGISTRY_KEY = $s.RegPath
    $p = Start-Process -FilePath $r.Host -ArgumentList ('"{0}" "{1}"' -f $r.Runtime, $r.Repo) -WorkingDirectory $r.Repo -WindowStyle Hidden -PassThru
    $null = $p.Handle
  } finally { foreach ($e in $saved.Keys) { [Environment]::SetEnvironmentVariable($e, $saved[$e]) } }
  $s.NewProc = $p
  if (-not (Wait-Ready $r.Repo)) { throw "fake host $role did not become ready" }
  $p
}

function Invoke-Cli($s, [string[]]$Extra = @(), [string]$KeyOverride, [string]$PipeOverride, [string]$ManifestOverride) {
  $key = if ($KeyOverride) { $KeyOverride } else { $s.Key }
  $pipe = if ($PipeOverride) { $PipeOverride } else { $s.Pipe }
  $mf = if ($ManifestOverride) { $ManifestOverride } else { $s.Manifest }
  $out = Join-Path $s.Dir ('cli-' + [guid]::NewGuid().ToString('N').Substring(0, 6))
  $a = @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', "`"$RollbackScript`"",
         '-Manifest', "`"$mf`"", '-RegistryKey', "`"$key`"", '-PipeName', "`"$pipe`"", '-WarmTimeoutSeconds', '20') + $Extra
  $savedJisyo = $env:DDSKK_USER_JISYO
  try {
    $env:DDSKK_USER_JISYO = 'stray-user-jisyo'      # must NOT reach the restored host
    $p = Start-Process -FilePath $psExe -ArgumentList $a -WindowStyle Hidden -PassThru -RedirectStandardOutput "$out.o" -RedirectStandardError "$out.e"
    $null = $p.Handle
  } finally { $env:DDSKK_USER_JISYO = $savedJisyo }
  $done = $p.WaitForExit(150000)
  if (-not $done) { try { $p.Kill() } catch {}; }   # our own pinned CLI child only
  $text = (Get-Content -LiteralPath "$out.o" -Raw -ErrorAction SilentlyContinue) + (Get-Content -LiteralPath "$out.e" -Raw -ErrorAction SilentlyContinue)
  [pscustomobject]@{ Exit = $(if ($done) { $p.ExitCode } else { -999 }); Text = [string]$text }
}

function Stop-ScenarioHosts($s) {
  $pids = @()
  foreach ($role in 'old', 'new', 'other') {
    $h = Get-Ready $s[$role].Repo
    if ($h.ContainsKey('pid')) { $pids += [int]$h['pid'] }
  }
  foreach ($procId in ($pids | Select-Object -Unique)) {
    $p = Get-Process -Id $procId -ErrorAction SilentlyContinue
    if (-not $p) { continue }
    $null = $p.Handle
    $img = $null; try { $img = $p.MainModule.FileName } catch {}
    # exact identity: our own fake-host copy inside the test temp, started after the test began
    if ($img -and $img.StartsWith($s.Dir + '\', [StringComparison]::OrdinalIgnoreCase) -and
        [IO.Path]::GetFileName($img) -ieq 'ddskk-engine-host.exe' -and $p.StartTime -ge $testStart.AddSeconds(-5)) {
      if (-not $p.HasExited) {
        try {
          $c = [IO.Pipes.NamedPipeClientStream]::new('.', $s.Pipe, [IO.Pipes.PipeDirection]::InOut)
          $c.Connect(1000); $c.ReadMode = [IO.Pipes.PipeTransmissionMode]::Message
          $b = [Text.Encoding]::UTF8.GetBytes("SHUTDOWN`n"); $c.Write($b, 0, $b.Length); $c.Flush(); $c.Dispose()
        } catch {}
        if (-not $p.WaitForExit(4000)) { $p.Kill(); $null = $p.WaitForExit(4000) }
      }
    }
    $p.Dispose()
  }
}

function Remove-Scenario($s) {
  try { Stop-ScenarioHosts $s } catch { Write-Host "cleanup warning: $($_.Exception.Message)" }
  if ($s.Key -match '^HKCU:\\Software\\NativeIME-test-rb[0-9a-f]{10}$' -and (Test-Path -LiteralPath $s.Key)) {
    Remove-Item -LiteralPath $s.Key -Recurse -Force
  }
  $dir = Assert-OwnTemp $s.Dir
  Remove-Item -LiteralPath $dir -Recurse -Force -ErrorAction SilentlyContinue
}

function Expected-Restored($s) {
  $o = $s.old
  @{ EngineHost = $o.Host; EngineExecutable = $o.Runtime; Repository = $o.Repo; HostPolicyExecutable = $o.Pol
     HostPolicyBundleManifest = $o.Man; CoreDll = $o.Core; PackageRoot = 'old-package-root'; QuailModule = $null
     AppBackend = 'old-app-backend'; AppModule = $null }
}
function Test-UntouchedExtras($s, [string]$label) {
  $k = Get-Item -LiteralPath $s.Key
  $ok = ($k.GetValueKind('PublishState') -eq 'DWord') -and ([int]$k.GetValue('PublishState') -eq 7)
  foreach ($i in 1..5) { $ok = $ok -and ($k.GetValueKind("NativePolicyFlag$i") -eq 'DWord') -and ([int]$k.GetValue("NativePolicyFlag$i") -eq ($i % 2)) }
  Check "$label PublishState + five policy-flag DWORDs unchanged" $ok
}
function Check-NoWrites($s, $r, [string]$label) {
  Check "$label exit nonzero" ($r.Exit -ne 0)
  Check "$label registry byte-identical" ((Get-RegSnapshot $s.Key) -ceq $s.Before)
  Check "$label live new host never contacted (no GOT)" (-not (Get-HostLog $s.new.Repo).Contains('GOT:'))
  Check "$label old host not started" (-not (Get-HostLog $s.old.Repo).Contains('READY'))
}

try {
  # -------- S1: happy path, real graceful handover --------
  $s = New-Scenario
  try {
    $np = Start-NewHost $s
    $r = Invoke-Cli $s @('-IdleConfirmed')
    Write-Host ($r.Text -replace "`r?`n", "`n  | ")
    Check 'S1 exit 0' ($r.Exit -eq 0)
    Check 'S1 output PASS + VERIFY STATE' ($r.Text.Contains('ROLLBACK: PASS') -and $r.Text.Contains('VERIFY: STATE ready'))
    Check 'S1 new host exited gracefully (code 0)' ($np.WaitForExit(15000) -and $np.ExitCode -eq 0)
    Check 'S1 new host received exactly SHUTDOWN' ((Get-HostLog $s.new.Repo).Contains('GOT:SHUTDOWN\n') -and (Get-HostLog $s.new.Repo).Contains('EXIT'))
    $exp = Expected-Restored $s
    foreach ($name in $exp.Keys) { Check "S1 restored $name" ((Get-RegValue $s.Key $name) -ceq $exp[$name]) }
    Check 'S1 absent values removed' ($null -eq (Get-RegValue $s.Key 'QuailModule') -and $null -eq (Get-RegValue $s.Key 'AppModule'))
    Test-UntouchedExtras $s 'S1'
    $rd = Get-Ready $s.old.Repo
    Check 'S1 old host started with original argv' ($rd['arg0'] -ceq $s.old.Runtime -and $rd['arg1'] -ceq $s.old.Repo)
    Check 'S1 scoped pipe env set explicitly' ($rd['pipe'] -ceq ('\\.\pipe\' + $s.Pipe))
    Check 'S1 scoped registry env set explicitly' ($rd['key'] -ceq $s.RegPath)
    Check 'S1 stray DDSKK_USER_JISYO removed for child' ($rd['jisyo'] -ceq '<none>')
    Check 'S1 old host image is the restored EngineHost' ($rd['image'] -ieq $s.old.Host)
    Check 'S1 STATUS verified on old host' ((Get-HostLog $s.old.Repo).Contains('GOT:STATUS\n'))
    $op = Get-Process -Id ([int]$rd['pid']) -ErrorAction SilentlyContinue
    Check 'S1 old host alive and windowless' ($null -ne $op -and -not $op.HasExited -and $op.MainWindowHandle -eq [IntPtr]::Zero)
    Check 'S1 manifest unchanged and old files intact' ((Test-Path $s.old.Core) -and (Test-Path $s.new.Core))
  } finally { Remove-Scenario $s }

  # -------- S2: occupied host, no -IdleConfirmed (even with -Force) --------
  $s = New-Scenario
  try {
    $np = Start-NewHost $s
    $r = Invoke-Cli $s @('-Force')
    Check-NoWrites $s $r 'S2'
    Check 'S2 error names -IdleConfirmed' ($r.Text.Contains('IdleConfirmed'))
    Check 'S2 -Force did not infer idle: host alive' (-not $np.HasExited)
  } finally { Remove-Scenario $s }

  # -------- S3: stale pointer aborts atomically --------
  $s = New-Scenario -RegistryEdit { param($s) Set-ItemProperty -LiteralPath $s.Key -Name AppBackend -Value 'someone-else-later' }
  try {
    $np = Start-NewHost $s
    $r = Invoke-Cli $s @('-IdleConfirmed')
    Check-NoWrites $s $r 'S3'
    Check 'S3 stale reported, nothing restored' ($r.Text.Contains('stale rollback manifest') -and $r.Text.Contains('AppBackend'))
    Check 'S3 host alive' (-not $np.HasExited)
  } finally { Remove-Scenario $s }

  # -------- S4: wrong peer image --------
  $s = New-Scenario -ManifestEdit { param($c, $s) ($c | Where-Object component -eq 'EngineHost').new = $s.other.Host }
  try {
    $np = Start-NewHost $s   # runs the 'new' copy while the registry names the 'other' copy
    $r = Invoke-Cli $s @('-IdleConfirmed')
    Check-NoWrites $s $r 'S4'
    Check 'S4 refused on peer image' ($r.Text.Contains('not the RegisteredHost'))
    Check 'S4 wrong host alive' (-not $np.HasExited)
  } finally { Remove-Scenario $s }

  # -------- S5: bad SHUTDOWN reply --------
  $s = New-Scenario
  try {
    Set-Content -LiteralPath (Join-Path $s.new.Dir 'fake-host.mode') -Value 'badreply'
    $np = Start-NewHost $s
    $r = Invoke-Cli $s @('-IdleConfirmed')
    Check 'S5 exit nonzero' ($r.Exit -ne 0)
    Check 'S5 registry byte-identical' ((Get-RegSnapshot $s.Key) -ceq $s.Before)
    Check 'S5 unexpected reply reported' ($r.Text.Contains('unexpected SHUTDOWN reply'))
    Check 'S5 old host not started' (-not (Get-HostLog $s.old.Repo).Contains('READY'))
  } finally { Remove-Scenario $s }

  # -------- S6: missing previous core file --------
  $s = New-Scenario -ManifestEdit { param($c, $s) ($c | Where-Object component -eq 'CoreDll').old = (Join-Path $s.old.Dir 'missing-core.dll') }
  try {
    $np = Start-NewHost $s
    $r = Invoke-Cli $s @('-IdleConfirmed')
    Check-NoWrites $s $r 'S6'
    Check 'S6 previous core missing error' ($r.Text.Contains('previous core missing'))
    Check 'S6 host alive' (-not $np.HasExited)
  } finally { Remove-Scenario $s }

  # -------- S7: indicator restart unsupported, rejected before writes --------
  $s = New-Scenario -RegistryEdit { param($s) New-ItemProperty -LiteralPath $s.Key -Name SettingsExe -Value 'new-indicator.exe' -PropertyType String -Force | Out-Null }
  try {
    $m = Get-Content -LiteralPath $s.Manifest -Raw | ConvertFrom-Json
    $m.components += [pscustomobject]@{ component = 'Indicator'; path = $s.Key; name = 'SettingsExe'; old = 'old-indicator.exe'; new = 'new-indicator.exe' }
    $m | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $s.Manifest -Encoding UTF8
    $s.Before = Get-RegSnapshot $s.Key
    $np = Start-NewHost $s
    foreach ($extra in @(@('-IdleConfirmed'), @('-IdleConfirmed', '-Force'))) {
      $r = Invoke-Cli $s $extra
      Check-NoWrites $s $r ('S7 [' + ($extra -join ' ') + ']')
      Check 'S7 unsupported-safe-path error' ($r.Text.Contains('unsupported-safe-path'))
    }
    Check 'S7 host alive' (-not $np.HasExited)
  } finally { Remove-Scenario $s }

  # -------- S8: free singleton, no -IdleConfirmed needed --------
  $s = New-Scenario
  try {
    $r = Invoke-Cli $s
    Write-Host ($r.Text -replace "`r?`n", "`n  | ")
    Check 'S8 exit 0 without any host or idle flag' ($r.Exit -eq 0)
    $exp = Expected-Restored $s
    foreach ($name in $exp.Keys) { Check "S8 restored $name" ((Get-RegValue $s.Key $name) -ceq $exp[$name]) }
    Test-UntouchedExtras $s 'S8'
    Check 'S8 old host ready' ((Get-Ready $s.old.Repo)['image'] -ieq $s.old.Host)
  } finally { Remove-Scenario $s }

  # -------- S9: DryRun is nonmutating, no pipe contact --------
  $s = New-Scenario
  try {
    $np = Start-NewHost $s
    $r = Invoke-Cli $s @('-DryRun')
    Check 'S9 dry run exit 0' ($r.Exit -eq 0)
    Check 'S9 dry run output' ($r.Text.Contains('[DRYRUN]'))
    Check 'S9 registry byte-identical' ((Get-RegSnapshot $s.Key) -ceq $s.Before)
    Check 'S9 no pipe contact' (-not (Get-HostLog $s.new.Repo).Contains('GOT:'))
    Check 'S9 host alive, old host not started' (-not $np.HasExited -and -not (Get-HostLog $s.old.Repo).Contains('READY'))
  } finally { Remove-Scenario $s }

  # -------- S10: explicit -Force value semantics on a stale pointer (still needs idle) --------
  $s = New-Scenario -RegistryEdit { param($s) Set-ItemProperty -LiteralPath $s.Key -Name AppBackend -Value 'someone-else-later' }
  try {
    $np = Start-NewHost $s
    $r = Invoke-Cli $s @('-Force')
    Check-NoWrites $s $r 'S10a force-without-idle'
    $r = Invoke-Cli $s @('-Force', '-IdleConfirmed')
    Check 'S10b force+idle exit 0' ($r.Exit -eq 0)
    Check 'S10b stale value overridden to the old value' ((Get-RegValue $s.Key 'AppBackend') -ceq 'old-app-backend')
    Check 'S10b new host gracefully exited' ($np.WaitForExit(15000) -and $np.ExitCode -eq 0)
    Test-UntouchedExtras $s 'S10b'
  } finally { Remove-Scenario $s }

  # -------- S11: scope validation, before any contact --------
  $s = New-Scenario
  try {
    $np = Start-NewHost $s
    $r = Invoke-Cli $s -KeyOverride 'HKCU:\Software\Classes'
    Check 'S11a foreign registry key rejected' ($r.Exit -ne 0 -and $r.Text.Contains('RegistryKey must be'))
    $r = Invoke-Cli $s -PipeOverride 'ddskk-ime-v1'
    Check 'S11b private key + production pipe rejected' ($r.Exit -ne 0 -and $r.Text.Contains('private -PipeName'))
    foreach ($variant in 'DDSKK-IME-V1', 'Ddskk-Ime-V1') {
      $r = Invoke-Cli $s -PipeOverride $variant
      Check "S11b private key + production pipe case variant $variant rejected" ($r.Exit -ne 0 -and $r.Text.Contains('private -PipeName'))
    }
    # Production scope + private pipe: rejected during parameter validation (no production read, no mutex, no contact).
    foreach ($prodKey in 'HKCU:\Software\NativeIME', 'HKCU:\SOFTWARE\NATIVEIME') {
      $r = Invoke-Cli $s -KeyOverride $prodKey
      Check "S11d production key [$prodKey] + private pipe rejected" ($r.Exit -ne 0 -and $r.Text.Contains('requires the production pipe') -and -not $r.Text.Contains('START'))
    }
    $r = Invoke-Cli $s -PipeOverride '\\.\pipe\x'
    Check 'S11c non-bare pipe rejected' ($r.Exit -ne 0 -and $r.Text.Contains('bare pipe name'))
    Check 'S11 nothing contacted or changed' ((Get-RegSnapshot $s.Key) -ceq $s.Before -and -not (Get-HostLog $s.new.Repo).Contains('GOT:') -and -not $np.HasExited)
    foreach ($bad in @(@{ path = 'HKCU:\Software\NativeIME-test-rbffffffffff'; label = 'other private key' },
                       @{ path = 'HKCU:\Software\Classes\CLSID\{80B44B14-B866-4EF4-A394-4FF1D87D5185}\InprocServer32'; label = 'CLSID (real hive)' },
                       @{ path = 'HKCU:\Software\NativeIME'; label = 'production key' })) {
      $m = Get-Content -LiteralPath $s.Manifest -Raw | ConvertFrom-Json
      $m.components += [pscustomobject]@{ component = 'DLL'; path = $bad.path; name = '(default)'; old = 'x'; new = 'y' }
      $bm = Join-Path $s.Dir ('bad-' + [guid]::NewGuid().ToString('N').Substring(0, 6) + '.json')
      $m | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $bm -Encoding UTF8
      $r = Invoke-Cli $s @('-IdleConfirmed') -ManifestOverride $bm
      Check "S11 component in $($bad.label) rejected" ($r.Exit -ne 0 -and $r.Text.Contains('outside'))
    }
    Check 'S11 still nothing contacted or changed' ((Get-RegSnapshot $s.Key) -ceq $s.Before -and -not (Get-HostLog $s.new.Repo).Contains('GOT:') -and -not $np.HasExited)
  } finally { Remove-Scenario $s }

  # -------- S13: schema2 core-only record scope must equal the selected key --------
  $s = New-Scenario
  try {
    $np = Start-NewHost $s
    function New-Schema2([string]$name, [string]$recordKey, [string]$componentPath) {
      $p = Join-Path $s.Dir ("$name.json")
      ([ordered]@{ schema = 2; core_only = $true; registry_key = $recordKey; created_at = (Get-Date).ToString('o')
        core = $s.new.Core; previous = @{ core = $s.old.Core }
        components = @([pscustomobject]@{ component = 'CoreDll'; path = $componentPath; name = 'CoreDll'; old = $s.old.Core; new = $s.new.Core }) } |
        ConvertTo-Json -Depth 5) | Set-Content -LiteralPath $p -Encoding UTF8
      $p
    }
    $cases = @(
      @{ n = 's2-prod-record'; rk = 'HKCU:\Software\NativeIME'; cp = $s.Key; label = 'production registry_key under private flag' },
      @{ n = 's2-other-private'; rk = 'HKCU:\Software\NativeIME-test-rbffffffffff'; cp = $s.Key; label = 'other private registry_key' },
      @{ n = 's2-prod-component'; rk = $s.Key; cp = 'HKCU:\Software\NativeIME'; label = 'production component path under private flag' })
    foreach ($c in $cases) {
      $r = Invoke-Cli $s -ManifestOverride (New-Schema2 $c.n $c.rk $c.cp)
      Check "S13 corrupted scope ($($c.label)) rejected" ($r.Exit -ne 0 -and $r.Text.Contains('outside the selected scope'))
    }
    Check 'S13 corrupted-scope records changed/contacted nothing' ((Get-RegSnapshot $s.Key) -ceq $s.Before -and -not (Get-HostLog $s.new.Repo).Contains('GOT:') -and -not $np.HasExited)
    $r = Invoke-Cli $s -ManifestOverride (New-Schema2 's2-ok' $s.Key $s.Key)
    Check 'S13 matching schema2 core-only restore exit 0' ($r.Exit -eq 0 -and $r.Text.Contains('CORE ROLLBACK: restored=1 (no process restart)'))
    Check 'S13 core restored, host pointer untouched' ((Get-RegValue $s.Key 'CoreDll') -ceq $s.old.Core -and (Get-RegValue $s.Key 'EngineHost') -ceq $s.new.Host)
    Check 'S13 no restart or pipe contact on core-only' (-not $np.HasExited -and -not (Get-HostLog $s.new.Repo).Contains('GOT:') -and -not (Get-HostLog $s.old.Repo).Contains('READY'))
  } finally { Remove-Scenario $s }

  # -------- S12: source hygiene --------
  $src = Get-Content -LiteralPath $RollbackScript -Raw
  Check 'S12 no process-name kill paths in rollback-live' ($src -notmatch 'Get-Process|Stop-Process|Stop-DdskkLiveHost|\.Kill\(')
  Check 'S12 production pipe/key only as defaults' ((@([regex]::Matches($src, "ddskk-ime-v1")).Count) -le 3)
} finally {
  try {
    $full = [IO.Path]::GetFullPath($work)
    if (-not $full.StartsWith($tempRoot + '', [StringComparison]::OrdinalIgnoreCase) -or
        -not ([IO.Path]::GetFileName($full)).StartsWith('ddskk-rbtest-')) { throw "refusing to remove $full" }
    Remove-Item -LiteralPath $full -Recurse -Force -ErrorAction SilentlyContinue
  } catch { Write-Host "cleanup warning: $($_.Exception.Message)" }
}
Write-Host "RESULT assertions=$($script:pass + $script:fail) pass=$($script:pass) fail=$($script:fail)"
if ($script:fail -gt 0) { exit 1 }
exit 0
