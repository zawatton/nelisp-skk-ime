<#
.SYNOPSIS
  Restores only the NeLisp IME runtime pointers changed by a deployment.

.DESCRIPTION
  No deployed directory is overwritten or deleted. Registry pointers are
  restored from rollback.json only if EVERY guarded value still equals the
  deployment's new value; otherwise the rollback aborts before any change
  (-Force overrides the guard). Legacy manifests warn and retain unguarded
  restoration; schema2 core-only manifests never restart a process.

  Any rollback that restores a host-affecting pointer (EngineHost, Repository,
  EngineExecutable, HostPolicyExecutable, HostPolicyBundleManifest) uses the
  shared graceful gate: a free host singleton is taken without pipe contact; an
  occupied one is handed over (verified peer image, SHUTDOWN, exact OK, exit)
  ONLY with -IdleConfirmed, which -Force never implies. That one mutex is held
  through every pointer write and released once before the restored host
  starts. No process is ever killed. Restarting the indicator/UI is NOT
  supported: such a rollback is rejected before any write.

  -RegistryKey / -PipeName select the scope (default HKCU:\Software\NativeIME and
  ddskk-ime-v1). A private scope is HKCU:\Software\NativeIME-test-<id> with a
  non-default bare pipe name, for private tests.
#>
[CmdletBinding()]
param(
  [Parameter(Mandatory = $true)][string]$Manifest,
  [switch]$DryRun,
  [switch]$Force,
  [switch]$IdleConfirmed,
  [int]$WarmTimeoutSeconds = 60,
  [string]$RegistryKey = 'HKCU:\Software\NativeIME',
  [string]$PipeName = 'ddskk-ime-v1'
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'live-host-processes.ps1')
. (Join-Path $PSScriptRoot 'core-deployment.ps1')
. (Join-Path $PSScriptRoot 'live-host-switch.ps1')

$defaultRegistryKey = 'HKCU:\Software\NativeIME'
$defaultPipeName = 'ddskk-ime-v1'
if ($RegistryKey -notmatch '^HKCU:\\Software\\NativeIME(?:-test-[A-Za-z0-9-]+)?$') {
  throw "RegistryKey must be $defaultRegistryKey or HKCU:\Software\NativeIME-test-<id>: $RegistryKey"
}
if ($PipeName -notmatch '^[A-Za-z0-9._-]+$') { throw "PipeName must be a bare pipe name: $PipeName" }
# Scope pairing is an iff: production key <=> production pipe. Windows pipe names are
# case-insensitive, so compare ordinally ignoring case and normalize a recognized
# production spelling to the exact default (it names the host singleton mutex).
$privateScope = -not [string]::Equals($RegistryKey, $defaultRegistryKey, [StringComparison]::OrdinalIgnoreCase)
$productionPipe = [string]::Equals($PipeName, $defaultPipeName, [StringComparison]::OrdinalIgnoreCase)
if ($privateScope -and $productionPipe) {
  throw 'A private -RegistryKey requires a private -PipeName; refusing to pair it with the production pipe'
}
if (-not $privateScope -and -not $productionPipe) {
  throw 'The production -RegistryKey requires the production pipe; a private -PipeName requires a private -RegistryKey'
}
if (-not $privateScope) { $RegistryKey = $defaultRegistryKey; $PipeName = $defaultPipeName }
$nativeImeKey = $RegistryKey
$hostPointerNames = @('EngineHost', 'EngineExecutable', 'Repository', 'HostPolicyExecutable', 'HostPolicyBundleManifest')

function Assert-RollbackScope {
  param([object[]]$Components)
  foreach ($entry in $Components) {
    $path = [string]$entry.path
    if ($path -match '^HKCU:\\Software\\NativeIME(?:-test-[A-Za-z0-9-]+)?(?:\\|$)') {
      if ($path -ine $nativeImeKey -and -not $path.StartsWith($nativeImeKey + '\', [StringComparison]::OrdinalIgnoreCase)) {
        throw "component $($entry.component) path [$path] is outside the selected scope [$nativeImeKey]"
      }
      if (($entry.component -in @('HostPolicyExecutable', 'HostPolicyBundleManifest') -or
           $entry.name -in @('HostPolicyExecutable', 'HostPolicyBundleManifest')) -and $path -ine $nativeImeKey) {
        throw "policy component $($entry.component) must live directly in the selected key [$nativeImeKey]"
      }
    } elseif ($privateScope) {
      throw "component $($entry.component) path [$path] is outside the private scope [$nativeImeKey]"
    }
  }
}

function Get-RollbackState {
  $lines = @(foreach ($entry in $script:planComponents) {
    "$($entry.path)|$($entry.name)=" + (Format-NativeImePointer (Get-NativeImePointer $entry.path $entry.name))
  })
  foreach ($name in $hostPointerNames) {
    $lines += "$nativeImeKey|$name=" + (Format-NativeImePointer (Get-NativeImePointer $nativeImeKey $name))
  }
  return ($lines -join "`n")
}

function Assert-RollbackStateUnchanged {
  param([string]$When)
  if ((Get-RollbackState) -cne $script:capturedState) {
    throw "host/runtime/repository or guarded pointers changed after rollback preparation ($When); nothing was restored"
  }
}

function Start-RestoredHost {
  param([string]$HostExe, [string]$Runtime, [string]$Repository, [string]$PipeBareName, [string]$Key, [int]$TimeoutSeconds)
  $psi = [Diagnostics.ProcessStartInfo]::new()
  $psi.FileName = $HostExe
  $psi.Arguments = '"{0}" "{1}"' -f $Runtime, $Repository
  $psi.WorkingDirectory = $Repository
  $psi.UseShellExecute = $false
  $psi.CreateNoWindow = $true
  $psi.WindowStyle = [Diagnostics.ProcessWindowStyle]::Hidden
  foreach ($name in 'DDSKK_USER_JISYO', 'DDSKK_USER_JISYO_SAVE_BATCH_SIZE', 'DDSKK_ENGINE_IDLE_GC_MS',
                    'DDSKK_HOST_POLICY_EXECUTABLE', 'DDSKK_HOST_BUNDLE_MANIFEST') {
    [void]$psi.EnvironmentVariables.Remove($name)
  }
  # Explicit scope: never inherit (or lose) the selection and fall back to production defaults.
  $psi.EnvironmentVariables['DDSKK_PIPE_NAME'] = '\\.\pipe\' + $PipeBareName
  $psi.EnvironmentVariables['NATIVEIME_REGISTRY_KEY'] = $Key.Substring('HKCU:\'.Length)
  $child = [Diagnostics.Process]::Start($psi)
  $null = $child.Handle
  Write-Host "START : host pid=$($child.Id)"
  try {
    $sw = [Diagnostics.Stopwatch]::StartNew()
    $limit = [int64]$TimeoutSeconds * 1000
    $pipe = $null
    while ($null -eq $pipe -and $sw.ElapsedMilliseconds -lt $limit) {
      if ($child.HasExited) { throw "restored host pid $($child.Id) exited with code $($child.ExitCode)" }
      $candidate = [IO.Pipes.NamedPipeClientStream]::new('.', $PipeBareName, [IO.Pipes.PipeDirection]::InOut, [IO.Pipes.PipeOptions]::Asynchronous)
      try { $candidate.Connect(500); $pipe = $candidate }
      catch { $candidate.Dispose(); Start-Sleep -Milliseconds 250 }
    }
    if ($null -eq $pipe) { throw "restored host did not open \\.\pipe\$PipeBareName" }
    try {
      $pipe.ReadMode = [IO.Pipes.PipeTransmissionMode]::Message
      [uint32]$serverPid = 0
      if (-not [NativeImeGracefulSwitchNative]::GetNamedPipeServerProcessId($pipe.SafePipeHandle.DangerousGetHandle(), [ref]$serverPid)) {
        throw 'GetNamedPipeServerProcessId failed for the restored host pipe'
      }
      if ([int]$serverPid -ne $child.Id) { throw "pipe peer pid $serverPid is not the restored host pid $($child.Id)" }
      $actual = $child.MainModule.FileName
      if (-not [string]::Equals([IO.Path]::GetFullPath($actual), [IO.Path]::GetFullPath($HostExe), [StringComparison]::OrdinalIgnoreCase)) {
        throw "pipe peer image [$actual] is not the registered host [$HostExe]"
      }
      $request = [Text.Encoding]::ASCII.GetBytes("STATUS`n")
      $pipe.Write($request, 0, $request.Length)
      $pipe.Flush()
      $buffer = [byte[]]::new(8192)
      $read = $pipe.ReadAsync($buffer, 0, $buffer.Length)
      $wait = [int][Math]::Max(1000, [Math]::Min(10000, $limit - $sw.ElapsedMilliseconds))
      if (-not $read.Wait($wait)) { throw 'timed out waiting for the STATUS reply' }
      $count = $read.GetAwaiter().GetResult()
      $reply = [Text.Encoding]::ASCII.GetString($buffer, 0, $count).Trim()
      if (-not $pipe.IsMessageComplete -or -not $reply.StartsWith('STATE ')) { throw "unexpected STATUS reply: $reply" }
      Write-Host "VERIFY: $reply"
    } finally { $pipe.Dispose() }
  } finally { $child.Dispose() }
}

$Manifest = [IO.Path]::GetFullPath($Manifest)
if (-not (Test-Path -LiteralPath $Manifest)) { throw "manifest not found: $Manifest" }
$record = Get-Content -LiteralPath $Manifest -Raw | ConvertFrom-Json
if ($record.schema -eq 2) {
  # Core-only record: its own scope must be the selected key, or a private flag could restore a production record.
  if (-not $record.PSObject.Properties['registry_key'] -or
      -not [string]::Equals([string]$record.registry_key, $nativeImeKey, [StringComparison]::OrdinalIgnoreCase)) {
    throw "schema2 registry_key [$($record.registry_key)] is outside the selected scope [$nativeImeKey]; nothing was changed"
  }
  foreach ($entry in @(Get-NativeImeRollbackComponents -Record $record -RegistryKey $nativeImeKey)) {
    if (-not [string]::Equals([string]$entry.path, $nativeImeKey, [StringComparison]::OrdinalIgnoreCase)) {
      throw "schema2 component $($entry.component) path [$($entry.path)] is outside the selected scope [$nativeImeKey]; nothing was changed"
    }
  }
  Assert-RollbackScope -Components @(Get-NativeImeRollbackComponents -Record $record -RegistryKey $nativeImeKey)
  Restore-NativeImeCore -Record $record -DryRun:$DryRun -Force:$Force
  exit 0
}

if ($record.schema -ne 1 -or
    (-not $record.PSObject.Properties['components'] -and -not $record.PSObject.Properties['previous'])) {
  throw "unsupported rollback manifest: $Manifest"
}

$policyGate = $null
try {
# ---- Preparation: capture first, then judge everything before any change. ----
$planComponents = @(Get-NativeImeRollbackComponents -Record $record -RegistryKey $nativeImeKey -WarningAction SilentlyContinue)
Assert-RollbackScope -Components $planComponents
$capturedState = Get-RollbackState
$capturedHost = Get-NativeImePointer $nativeImeKey 'EngineHost'

$stale = @(); $planned = @()
foreach ($entry in $planComponents) {
  $live = Get-NativeImePointer $entry.path $entry.name
  if ($entry.PSObject.Properties['new'] -and -not $Force -and $live -cne $entry.new) {
    $stale += "$($entry.path)\$($entry.name) live=$(Format-NativeImePointer $live), deployment set=$(Format-NativeImePointer $entry.new)"
  } else { $planned += $entry }
}
if ($stale.Count -gt 0) {
  throw ("stale rollback manifest; nothing was changed (use -Force to override): " + ($stale -join '; '))
}
if (@($planned | Where-Object { $_.component -eq 'Indicator' }).Count -gt 0) {
  throw 'unsupported-safe-path: rolling back the Indicator/UI would require restarting it, which this release cannot do without killing a process by name; nothing was changed'
}
foreach ($entry in $planned) {
  if ($entry.component -eq 'CoreDll' -and $entry.old -and -not (Test-Path -LiteralPath ([string]$entry.old) -PathType Leaf)) {
    throw "previous core missing: $($entry.old)"
  }
}
$plannedRestartHost = @($planned | Where-Object { $_.component -in $hostPointerNames }).Count -gt 0
if ($plannedRestartHost) {
  $resulting = @{}
  foreach ($name in 'EngineHost', 'EngineExecutable', 'Repository') { $resulting[$name] = Get-NativeImePointer $nativeImeKey $name }
  foreach ($entry in $planned) {
    if ($entry.path -ieq $nativeImeKey -and $entry.name -in @('EngineHost', 'EngineExecutable', 'Repository')) { $resulting[$entry.name] = $entry.old }
  }
  foreach ($name in 'EngineHost', 'EngineExecutable') {
    if (-not $resulting[$name] -or -not (Test-Path -LiteralPath ([string]$resulting[$name]) -PathType Leaf)) {
      throw "cannot restart the restored host: resulting $name [$($resulting[$name])] is absent or missing; nothing was changed"
    }
  }
  if (-not $resulting['Repository'] -or -not (Test-Path -LiteralPath ([string]$resulting['Repository']) -PathType Container)) {
    throw "cannot restart the restored host: resulting Repository [$($resulting['Repository'])] is absent or missing; nothing was changed"
  }
}

# ---- Host-affecting rollback: shared graceful gate (idle is never inferred). ----
if ($plannedRestartHost) {
  $confirm = { param([string]$RegisteredHost) Assert-RollbackStateUnchanged 'at the host gate' }
  $policyGate = Enter-NativeImePolicySwitch -PipeName $PipeName -RegisteredHost $capturedHost -DryRun:$DryRun `
    -IdleConfirmed:$IdleConfirmed -ConfirmRegisteredHost $confirm
}
if (-not $DryRun) { Assert-RollbackStateUnchanged 'before restore' }

$components = @(Get-NativeImeRollbackComponents -Record $record -RegistryKey $nativeImeKey)
$restored = @(Restore-NativeImeComponents -Components $components -DryRun:$DryRun -Force:$Force)
$restartHost = @($restored | Where-Object { $_.component -in @('EngineHost', 'Repository', 'EngineExecutable', 'HostPolicyExecutable', 'HostPolicyBundleManifest') }).Count -gt 0
$restartIndicator = @($restored | Where-Object { $_.component -eq 'Indicator' }).Count -gt 0
if ($DryRun) {
  if ($restartHost) {
    Write-Host "[DRYRUN] would start host using the resulting EngineHost/Repository and verify STATUS on \\.\pipe\$PipeName"
  }
  exit 0
}
if ($restartIndicator) { throw 'unsupported-safe-path: Indicator/UI restart is not supported' }

if ($restartHost) {
  # Release the single owned gate exactly once, immediately before the restored host starts.
  if ($policyGate) { $policyGate.ReleaseMutex(); $policyGate.Dispose(); $policyGate = $null }
  Start-RestoredHost -HostExe ([string](Get-NativeImePointer $nativeImeKey 'EngineHost')) `
    -Runtime ([string](Get-NativeImePointer $nativeImeKey 'EngineExecutable')) `
    -Repository ([string](Get-NativeImePointer $nativeImeKey 'Repository')) `
    -PipeBareName $PipeName -Key $nativeImeKey -TimeoutSeconds $WarmTimeoutSeconds
}

Write-Host 'ROLLBACK: PASS'
Write-Host 'NOTE: restart applications that already loaded ddskk-ime.dll.'
} finally {
  if ($policyGate) { try { $policyGate.ReleaseMutex() } catch {}; $policyGate.Dispose() }
}
