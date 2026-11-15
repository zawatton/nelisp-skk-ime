using namespace System.Management.Automation.Language
<#
Permanent regression test for the policy-switch wrapper (core-deployment.ps1:
Enter-NativeImePolicySwitch) and the ACTUAL policyConfirm callback extracted by
AST from deploy-live.ps1. Uses only unique private names: an HKCU
Software\NativeIME-test-graceful-<id> key, a private pipe name (sentinel server
only, never contacted) and the private mutex derived from it. No production
pipe/registry/process is read, written or stopped; no host is launched.

  -Mutate  Copies deploy-live.ps1 into the private run directory with the
           callback's stale comparison disabled, then runs the same checks
           against the copy. The mutant must be killed by the stale-* checks.

Exit codes: 0 normal pass | 1 normal failure, or mutant correctly killed
            2 setup error / zero selected tests or AST
            3 mutant failed at an unexpected assertion | 4 mutant survived
#>
[CmdletBinding()]
param([switch]$Mutate, [string]$ArtifactDirectory, [switch]$KeepArtifacts)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$scripts = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../scripts'))
$deployLive = Join-Path $scripts 'deploy-live.ps1'
. (Join-Path $scripts 'core-deployment.ps1')

$runId = [guid]::NewGuid().ToString('N')
$prefix = 'NativeIME-test-graceful-'
$parent = if ($ArtifactDirectory) { [IO.Path]::GetFullPath($ArtifactDirectory) } else { [IO.Path]::GetTempPath() }
$run = Join-Path $parent ($prefix + $runId)
$pipe = $prefix + $runId
$gateName = 'Local\ddskk-engine-host-' + ('\\.\pipe\' + $pipe).Replace('\', '_')   # private name only
$keyPath = 'HKCU:\Software\NativeIME-test-graceful-' + $runId
$script:checks = 0
$script:failures = [Collections.Generic.List[string]]::new()
function Check([bool]$ok, [string]$name) {
  $script:checks++
  if (-not $ok) { $script:failures.Add($name); Write-Host "FAIL $name" }
}
function Try-Run([scriptblock]$body) {
  try { [pscustomobject]@{ Ok = $true; Value = @(& $body); Error = '' } }
  catch { [pscustomobject]@{ Ok = $false; Value = @(); Error = $_.Exception.Message } }
}

Add-Type -TypeDefinition @'
using System; using System.Threading;
public static class NativeImeTestMutex {
  // Acquire/release on a different thread: same-thread WaitOne is recursive.
  public static bool ProbeFree(string name) {
    bool got = false;
    var t = new Thread(() => {
      using (var m = new Mutex(false, name)) {
        try { got = m.WaitOne(0); } catch (AbandonedMutexException) { got = true; }
        if (got) m.ReleaseMutex();
      }
    });
    t.Start(); t.Join(); return got;
  }
}
public sealed class NativeImeTestMutexHolder : IDisposable {
  readonly Thread t; readonly ManualResetEventSlim ready = new ManualResetEventSlim(false), stop = new ManualResetEventSlim(false);
  public bool Held;
  public NativeImeTestMutexHolder(string name) {
    t = new Thread(() => {
      using (var m = new Mutex(false, name)) {
        bool got; try { got = m.WaitOne(0); } catch (AbandonedMutexException) { got = true; }
        Held = got; ready.Set();
        if (got) { stop.Wait(); m.ReleaseMutex(); }
      }
    });
    t.IsBackground = true; t.Start(); ready.Wait();
  }
  public void Dispose() { stop.Set(); t.Join(); }
}
'@

function Get-Parsed([string]$path) {
  $errors = $null
  $ast = [Parser]::ParseFile($path, [ref]$null, [ref]$errors)
  Check ($errors.Count -eq 0) "source parses: $(Split-Path -Leaf $path)"
  $ast
}
function Get-CallbackAssignment($ast) {
  @($ast.FindAll({ param($n)
    $n -is [AssignmentStatementAst] -and $n.Left -is [VariableExpressionAst] -and $n.Left.VariablePath.UserPath -ceq 'policyConfirm' -and
    @($n.Right.FindAll({ param($m) $m -is [ScriptBlockExpressionAst] }, $false)).Count -eq 1 }, $true))
}
function Get-Snapshot {
  $item = Get-Item -LiteralPath $keyPath
  (($item.GetValueNames() | Sort-Object | ForEach-Object { "$_=$($item.GetValue($_))" }) -join '|')
}

$keyCreated = $false; $runCreated = $false; $sentinel = $null; $holder = $null
try {
  [void](New-Item -ItemType Directory -Path $run -ErrorAction Stop); $runCreated = $true

  # ---- AST selection (optionally on a mutated private copy) ----
  $sourcePath = $deployLive
  if ($Mutate) {
    $real = Get-Parsed $deployLive
    $sel = @(Get-CallbackAssignment $real)
    if ($sel.Count -ne 1) { throw "mutation setup: expected 1 policyConfirm callback, found $($sel.Count)" }
    $extent = $sel[0].Right.Extent
    $needle = '$policyPointerNow -cne $policyOldPointers[$policyPointerName]'
    if (([regex]::Matches($extent.Text, [regex]::Escape($needle))).Count -ne 1) { throw 'mutation setup: stale comparison not found exactly once' }
    $text = [IO.File]::ReadAllText($deployLive)
    $mutated = $text.Substring(0, $extent.StartOffset) + $extent.Text.Replace($needle, '$false') + $text.Substring($extent.EndOffset)
    $sourcePath = Join-Path $run 'deploy-live.mutant.ps1'
    [IO.File]::WriteAllText($sourcePath, $mutated)
  }
  $ast = Get-Parsed $sourcePath
  $assignments = @(Get-CallbackAssignment $ast)
  Check ($assignments.Count -eq 1) 'ast: exactly one policyConfirm callback assignment'
  if ($assignments.Count -ne 1) { throw 'zero or ambiguous AST selection' }
  $callbackAst = $assignments[0].Right.FindAll({ param($m) $m -is [ScriptBlockExpressionAst] }, $false)[0]
  $policyConfirm = $callbackAst.ScriptBlock.GetScriptBlock()   # the real callback body
  $cbCommands = @($callbackAst.FindAll({ param($m) $m -is [CommandAst] }, $true) | ForEach-Object { $_.GetCommandName() } | Sort-Object -Unique)
  Check (($cbCommands -join ',') -ceq 'Get-NativeImePointer') 'ast: callback only reads pointers (no write command)'
  $cbCompare = @($callbackAst.FindAll({ param($m) $m -is [BinaryExpressionAst] -and $m.Operator.ToString() -ceq 'Cne' }, $true))
  Check ($cbCompare.Count -eq 1) 'stale-ast: callback has one case-sensitive stale comparison'

  # Capture-before-validation order (stale-snapshot contract), source AST only.
  $capture = @($ast.FindAll({ param($n) $n -is [AssignmentStatementAst] -and $n.Left -is [IndexExpressionAst] -and
    $n.Left.Target -is [VariableExpressionAst] -and $n.Left.Target.VariablePath.UserPath -ceq 'policyOldPointers' -and
    $n.Extent.StartOffset -lt $callbackAst.Extent.StartOffset }, $true))
  Check ($capture.Count -eq 1) 'ast: one pointer capture assignment before the callback'
  function Get-FirstCommandOffset([string]$name) {
    $c = @($ast.FindAll({ param($n) $n -is [CommandAst] -and $n.GetCommandName() -ceq $name }, $true))
    Check ($c.Count -ge 1) "ast: command present $name"
    if ($c.Count) { ($c | Sort-Object { $_.Extent.StartOffset } | Select-Object -First 1) } else { $null }
  }
  $inputsCmd = Get-FirstCommandOffset 'Get-NativeImePolicyInputs'
  $copyCmd = Get-FirstCommandOffset 'Copy-NativeImePolicy'
  $prewarmCmd = Get-FirstCommandOffset 'Start-EngineHost'
  $enterCmd = Get-FirstCommandOffset 'Enter-NativeImePolicySwitch'
  if ($capture.Count -eq 1 -and $inputsCmd -and $copyCmd -and $prewarmCmd -and $enterCmd) {
    $o = $capture[0].Extent.StartOffset
    Check ($o -lt $inputsCmd.Extent.StartOffset -and $inputsCmd.Extent.StartOffset -lt $copyCmd.Extent.StartOffset -and
           $copyCmd.Extent.StartOffset -lt $prewarmCmd.Extent.StartOffset -and $prewarmCmd.Extent.StartOffset -lt $enterCmd.Extent.StartOffset) `
      'ast: capture precedes policy validation, copy, prewarm and boundary'
    $names = @($enterCmd.CommandElements | Where-Object { $_ -is [CommandParameterAst] } | ForEach-Object { $_.ParameterName })
    $passed = $enterCmd.Extent.Text -match '-ConfirmRegisteredHost\s+\$policyConfirm\b'
    Check ($passed -and ($names -contains 'RegisteredHost')) 'ast: boundary call passes the callback and RegisteredHost'
  }

  # ---- private registry state read by the real callback ----
  [void](New-Item -Path $keyPath); $keyCreated = $true
  $pointerNames = 'EngineHost', 'EngineExecutable', 'Repository'
  foreach ($n in $pointerNames) { [void](New-ItemProperty -Path $keyPath -Name $n -Value ("approved-$n") -PropertyType String) }
  $NativeImeKey = $keyPath
  $policyOldPointers = @{}
  foreach ($n in $pointerNames) { $policyOldPointers[$n] = Get-NativeImePointer $NativeImeKey $n }
  Check ($policyOldPointers['EngineHost'] -ceq 'approved-EngineHost') 'setup: private pointers captured'

  # ---- wrapper: DryRun and occupied refusals (no contact) ----
  $spyCalls = 0
  $spy = { param($h) $script:spyCalls++; $true }
  $sentinel = [IO.Pipes.NamedPipeServerStream]::new($pipe, [IO.Pipes.PipeDirection]::InOut, 1,
    [IO.Pipes.PipeTransmissionMode]::Byte, [IO.Pipes.PipeOptions]::Asynchronous)
  $contact = $sentinel.BeginWaitForConnection($null, $null)
  $holder = [NativeImeTestMutexHolder]::new($gateName)
  Check $holder.Held 'setup: private mutex held on another thread'

  $r = Try-Run { Enter-NativeImePolicySwitch -PipeName $pipe -DryRun -RegisteredHost 'x' -IdleConfirmed -ConfirmRegisteredHost $spy }
  Check ($r.Ok -and @($r.Value | Where-Object { $null -ne $_ }).Count -eq 0) 'dryrun: returns nothing even while the singleton is held'
  Check ($spyCalls -eq 0 -and -not $contact.IsCompleted) 'dryrun: no callback, no pipe contact'

  $r = Try-Run { Enter-NativeImePolicySwitch -PipeName $pipe -RegisteredHost 'x' -ConfirmRegisteredHost $spy }
  Check (-not $r.Ok -and $r.Error -match 'blocked by the existing host singleton' -and $r.Error -match 'No process was stopped') 'occupied no-idle: refused'
  Check ($spyCalls -eq 0 -and -not $contact.IsCompleted) 'occupied no-idle: no callback, no pipe contact'

  foreach ($identity in @($null, '')) {
    $r = Try-Run { if ($null -eq $identity) { Enter-NativeImePolicySwitch -PipeName $pipe -IdleConfirmed -ConfirmRegisteredHost $spy }
                   else { Enter-NativeImePolicySwitch -PipeName $pipe -IdleConfirmed -RegisteredHost $identity -ConfirmRegisteredHost $spy } }
    Check (-not $r.Ok -and $r.Error -match 'RegisteredHost is empty' -and $r.Error -match 'No process was stopped') "occupied missing identity [$identity]: refused"
    Check ($spyCalls -eq 0 -and -not $contact.IsCompleted) "occupied missing identity [$identity]: no callback, no pipe contact"
  }
  Check (-not [NativeImeTestMutex]::ProbeFree($gateName)) 'occupied: holder still owns the singleton after refusals'
  $holder.Dispose(); $holder = $null
  Check ([NativeImeTestMutex]::ProbeFree($gateName)) 'setup: holder release frees the private mutex (cross-thread probe)'

  # ---- wrapper: free path ----
  $r = Try-Run { Enter-NativeImePolicySwitch -PipeName $pipe }
  $gate = @($r.Value | Where-Object { $_ -is [Threading.Mutex] })
  Check ($r.Ok -and $gate.Count -eq 1) 'free legacy call without RegisteredHost returns the gate'
  Check (-not [NativeImeTestMutex]::ProbeFree($gateName)) 'free legacy: ownership is held by the caller'
  if ($gate.Count) { $gate[0].ReleaseMutex(); $gate[0].Dispose() }
  Check ([NativeImeTestMutex]::ProbeFree($gateName)) 'free legacy: released after caller release'

  $received = $null
  $r = Try-Run { Enter-NativeImePolicySwitch -PipeName $pipe -RegisteredHost 'reg-host' -ConfirmRegisteredHost { param($h) $script:received = $h; $false } }
  Check (-not $r.Ok -and $r.Error -match 'rejected the configuration before returning ownership' -and $received -ceq 'reg-host') 'free callback false: rejected with host identity passed'
  Check ([NativeImeTestMutex]::ProbeFree($gateName)) 'free callback false: ownership released'
  $r = Try-Run { Enter-NativeImePolicySwitch -PipeName $pipe -RegisteredHost 'reg-host' -ConfirmRegisteredHost { param($h) throw 'private callback failure' } }
  Check (-not $r.Ok -and $r.Error -match 'failed before returning ownership' -and $r.Error -match 'private callback failure') 'free callback error: refused'
  Check ([NativeImeTestMutex]::ProbeFree($gateName)) 'free callback error: ownership released'

  # ---- actual extracted callback ----
  $before = Get-Snapshot
  $r = Try-Run { & $policyConfirm 'approved-EngineHost' }
  Check ($r.Ok -and $r.Value.Count -eq 1 -and $r.Value[0] -is [bool] -and $r.Value[0]) 'callback unchanged: returns exactly true'
  Check ((Get-Snapshot) -ceq $before) 'callback unchanged: registry untouched'
  $r = Try-Run { Enter-NativeImePolicySwitch -PipeName $pipe -RegisteredHost $policyOldPointers['EngineHost'] -ConfirmRegisteredHost $policyConfirm }
  $gate = @($r.Value | Where-Object { $_ -is [Threading.Mutex] })
  Check ($r.Ok -and $gate.Count -eq 1 -and -not [NativeImeTestMutex]::ProbeFree($gateName)) 'wrapper+callback unchanged: ownership returned'
  if ($gate.Count) { $gate[0].ReleaseMutex(); $gate[0].Dispose() }
  Check ([NativeImeTestMutex]::ProbeFree($gateName)) 'wrapper+callback unchanged: released after caller release'

  foreach ($changed in $pointerNames + 'EngineHost-removed') {
    $target = $changed -replace '-removed$', ''
    if ($changed -ceq $target) { Set-ItemProperty -Path $keyPath -Name $target -Value ("changed-$target") }
    else { Remove-ItemProperty -Path $keyPath -Name $target }
    $before = Get-Snapshot
    $r = Try-Run { & $policyConfirm 'approved-EngineHost' }
    Check (-not $r.Ok -and $r.Error -match "stale $target pointer") "stale-reject: callback rejects changed $changed"
    Check ((Get-Snapshot) -ceq $before) "callback $changed rejection performed no registry write"
    $r = Try-Run { Enter-NativeImePolicySwitch -PipeName $pipe -RegisteredHost $policyOldPointers['EngineHost'] -ConfirmRegisteredHost $policyConfirm }
    $leak = @($r.Value | Where-Object { $_ -is [Threading.Mutex] })
    Check (-not $r.Ok -and $leak.Count -eq 0 -and $r.Error -match 'failed before returning ownership' -and $r.Error -match "stale $target pointer") "stale-wrapper: $changed refused before ownership"
    foreach ($m in $leak) { try { $m.ReleaseMutex() } catch {}; $m.Dispose() }
    Check ([NativeImeTestMutex]::ProbeFree($gateName)) "stale-wrapper: $changed leaves the singleton free"
    [void](New-ItemProperty -Path $keyPath -Name $target -Value ("approved-$target") -PropertyType String -Force)
  }
  Check ((Get-NativeImePointer $keyPath 'Repository') -ceq 'approved-Repository') 'cleanup-state: private pointers restored'
} catch {
  Write-Host "SETUP/ERROR: $($_.Exception.Message)"
  $script:failures.Add('error: ' + $_.Exception.Message)
  $script:setupError = $true
} finally {
  if ($holder) { try { $holder.Dispose() } catch {} }
  if ($sentinel) { try { $sentinel.Dispose() } catch {} }
  # Guarded cleanup: only the exact private key/dir created by this process.
  if ($keyCreated -and $keyPath -cmatch '^HKCU:\\Software\\NativeIME-test-graceful-[0-9a-f]{32}$' -and $keyPath.EndsWith($runId)) {
    Remove-Item -LiteralPath $keyPath -Recurse -Force -ErrorAction SilentlyContinue
  }
}
$setupError = [bool](Get-Variable -Name setupError -Scope Script -ErrorAction SilentlyContinue)
$failed = @($script:failures)
$exit = 0
if ($setupError -or $script:checks -eq 0) { Write-Host 'zero selected tests or setup error'; $exit = 2 }
elseif ($Mutate) {
  $allStale = @($failed | Where-Object { $_ -notmatch '^stale-' }).Count -eq 0
  $coversAll = @($pointerNames | Where-Object { $n = $_; @($failed | Where-Object { $_ -ceq "stale-reject: callback rejects changed $n" }).Count -eq 0 }).Count -eq 0
  if ($failed.Count -eq 0) { Write-Host 'MUTANT SURVIVED'; $exit = 4 }
  elseif ($allStale -and $coversAll) { Write-Host 'MUTANT KILLED at stale-* assertions'; $exit = 1 }
  else { Write-Host 'MUTANT failed at unexpected assertions'; $exit = 3 }
} elseif ($failed.Count) { $exit = 1 }
Write-Host ("RESULT mode={0} checks={1} failed={2} exit={3} run={4}" -f $(if ($Mutate) { 'mutate' } else { 'normal' }), $script:checks, $failed.Count, $exit, $run)
if ($runCreated -and -not $KeepArtifacts -and $exit -eq 0 -and (Split-Path -Leaf $run) -ceq ($prefix + $runId)) {
  Remove-Item -LiteralPath $run -Recurse -Force -ErrorAction SilentlyContinue
} elseif ($runCreated) { $failed | Set-Content -LiteralPath (Join-Path $run 'failures.txt') }
exit $exit
