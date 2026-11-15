# Shared by core-only deployment/rollback and private tests. No process actions.
function Get-NativeImePointer {
  param([string]$Path, [string]$Name)
  $item = if (Test-Path -LiteralPath $Path) { Get-ItemProperty -LiteralPath $Path -ErrorAction Stop } else { $null }
  $property = if ($item) { $item.PSObject.Properties[$Name] } else { $null }
  if ($property) { return [string]$property.Value }
  return $null
}

function Format-NativeImePointer {
  param($Value)
  if ($null -eq $Value) { return '<absent>' }
  return "[$Value]"
}

function New-NativeImeDeploymentComponents {
  param([string]$RegistryKey, [string]$ClsidKey, [string]$RunKey,
        [string]$RunName = 'NeLisp IME Sumi',
        [string]$Dll, [string]$CoreDll, [string]$EngineHost,
        [string]$Repository, [string]$Indicator, [string]$EngineExecutable,
        [string]$HostPolicyExecutable, [string]$HostPolicyBundleManifest)
  $writes = @(
    @('DLL', $ClsidKey, '(default)', $Dll),
    @('CoreDll', $RegistryKey, 'CoreDll', $CoreDll),
    @('EngineHost', $RegistryKey, 'EngineHost', $EngineHost),
    @('EngineExecutable', $RegistryKey, 'EngineExecutable', $EngineExecutable),
    @('HostPolicyExecutable', $RegistryKey, 'HostPolicyExecutable', $HostPolicyExecutable),
    @('HostPolicyBundleManifest', $RegistryKey, 'HostPolicyBundleManifest', $HostPolicyBundleManifest),
    @('Repository', $RegistryKey, 'Repository', $Repository),
    @('Indicator', $RegistryKey, 'SettingsExe', $Indicator),
    @('Sumi', $RunKey, $RunName, $(if ($Indicator) { '"' + $Indicator + '"' } else { $null }))
  )
  foreach ($write in $writes) {
    if (-not $write[3]) { continue }
    [pscustomobject]@{ component=$write[0]; path=$write[1]; name=$write[2]
      old=(Get-NativeImePointer $write[1] $write[2]); new=$write[3] }
  }
}

function Get-NativeImeRollbackComponents {
  [CmdletBinding()]
  param($Record,
        [string]$RegistryKey = 'HKCU:\Software\NativeIME',
        [string]$ClsidKey = 'HKCU:\Software\Classes\CLSID\{80B44B14-B866-4EF4-A394-4FF1D87D5185}\InprocServer32',
        [string]$RunKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run')
  if ($Record.PSObject.Properties['components']) { return $Record.components }
  $writes = @(@('DLL', $ClsidKey, '(default)', 'dll'),
      @('CoreDll', $RegistryKey, 'CoreDll', 'core'),
      @('EngineHost', $RegistryKey, 'EngineHost', 'engine_host'),
      @('Repository', $RegistryKey, 'Repository', 'repository'),
      @('Indicator', $RegistryKey, 'SettingsExe', 'settings_exe'),
      @('Sumi', $RunKey, 'NeLisp IME Sumi', 'sumi_run'))
  if ($Record.schema -eq 2) {
    $writes = @( ,@('CoreDll', [string]$Record.registry_key, 'CoreDll', 'core'))
  }
  $components = @(foreach ($write in $writes) {
    $property = $Record.previous.PSObject.Properties[$write[3]]
    if ($property) {
      [pscustomobject]@{ component=$write[0]; path=$write[1]; name=$write[2]; old=$property.Value }
    }
  })
  Write-Warning ('Legacy rollback manifest has no component list or deployed-value guard; it would touch: ' +
    (($components | ForEach-Object { "$($_.path)\$($_.name)" }) -join ', '))
  return $components
}

function Restore-NativeImeComponents {
  [CmdletBinding()]
  param([object[]]$Components, [switch]$DryRun, [switch]$Force)
  foreach ($entry in $Components) {
    if (($entry.component -in @('HostPolicyExecutable', 'HostPolicyBundleManifest') -or $entry.name -in @('HostPolicyExecutable', 'HostPolicyBundleManifest')) -and
        ($entry.name -cne $entry.component -or $entry.path -notmatch '^HKCU:\\Software\\NativeIME(?:-test-[A-Za-z0-9-]+)?$')) {
      throw 'Policy rollback component must name its exact NativeIME registry value'
    }
  }
  foreach ($entry in $Components) {
    $live = Get-NativeImePointer $entry.path $entry.name
    $liveLabel = Format-NativeImePointer $live
    $label = "$($entry.path)\$($entry.name)"
    if ($entry.PSObject.Properties['new'] -and -not $Force -and $live -cne $entry.new) {
      Write-Host "SKIP: $label live=$liveLabel, deployment set=$(Format-NativeImePointer $entry.new); use -Force to override"
      continue
    }
    $target = if ($null -eq $entry.old) { '<absent: remove value>' } else { "[$($entry.old)]" }
    if ($DryRun) {
      Write-Host "[DRYRUN] would restore $label from $liveLabel to $target"
    } else {
      if ($null -eq $entry.old) {
        Remove-ItemProperty -LiteralPath $entry.path -Name $entry.name -ErrorAction SilentlyContinue
      } else {
        if ($entry.component -eq 'CoreDll' -and $entry.old -and
            -not (Test-Path -LiteralPath ([string]$entry.old) -PathType Leaf)) {
          throw "previous core missing: $($entry.old)"
        }
        if (-not (Test-Path -LiteralPath $entry.path)) { New-Item -Path $entry.path -Force | Out-Null }
        New-ItemProperty -LiteralPath $entry.path -Name $entry.name -Value ([string]$entry.old) -PropertyType String -Force | Out-Null
      }
      Write-Host "RESTORE: $label from $liveLabel to $target"
    }
    $entry
  }
}

# Policy artifacts are data-bound to the selected host/runtime/source. No child
# is launched and no registry value is changed by these preparation helpers.
function Get-NativeImePolicyInputs {
  param([Parameter(Mandatory)][string]$Executable, [string]$Receipt,
        [Parameter(Mandatory)][string]$HostExecutable,
        [Parameter(Mandatory)][string]$RuntimeExecutable,
        [Parameter(Mandatory)][string]$Repository)
  $Executable = (Resolve-Path -LiteralPath $Executable).Path
  if (-not $Receipt) { $Receipt = [IO.Path]::ChangeExtension($Executable, '.build.json') }
  $Receipt = (Resolve-Path -LiteralPath $Receipt).Path
  $HostExecutable = (Resolve-Path -LiteralPath $HostExecutable).Path
  $RuntimeExecutable = (Resolve-Path -LiteralPath $RuntimeExecutable).Path
  $source = Join-Path $Repository 'engine/host-policy.el'
  $hashes = @{}
  foreach ($pair in @(@('host',$HostExecutable),@('runtime',$RuntimeExecutable),@('policy',$source),@('policy_executable',$Executable),@('policy_build_receipt',$Receipt))) {
    $hashes[$pair[0]] = (Get-FileHash -LiteralPath $pair[1] -Algorithm SHA256).Hash.ToLowerInvariant()
  }
  $record = Get-Content -LiteralPath $Receipt -Raw | ConvertFrom-Json
  if ($record.schema -cne 'host-policy-native-build-v1' -or $record.protocol -cne 'HP2' -or
      $record.canonical_source_sha256 -cne $hashes.policy -or $record.executable_sha256 -cne $hashes.policy_executable -or
      $record.compiler_sha256 -notmatch '^[0-9a-f]{64}$' -or -not $record.compiler_revision) {
    throw 'Native policy executable/source/compiler receipt mismatch'
  }
  $image = [Text.Encoding]::Unicode.GetString([IO.File]::ReadAllBytes($HostExecutable))
  foreach ($marker in 'DDSKK_HOST_POLICY_EXECUTABLE','HostPolicyBundleManifest') {
    if (-not $image.Contains($marker)) { throw "Host does not advertise native policy selection: $marker" }
  }
  [pscustomobject]@{ Executable=$Executable; Receipt=$Receipt; Hashes=$hashes }
}

function Copy-NativeImePolicy {
  param([Parameter(Mandatory)]$Inputs, [Parameter(Mandatory)][string]$Directory, [switch]$DryRun)
  $Directory = [IO.Path]::GetFullPath($Directory)
  if (Test-Path -LiteralPath $Directory) { throw 'Policy directory must be new and immutable' }
  $executable = Join-Path $Directory 'host-policy-native.exe'
  $receipt = Join-Path $Directory 'host-policy-native.build.json'
  $manifest = Join-Path $Directory 'bundle.manifest'
  $lines = @('schema=2','contract=engine-host-v1','policy_ipc=HP2','mode=policy')
  foreach ($name in 'host','runtime','policy','policy_executable','policy_build_receipt') { $lines += ($name + '_sha256=' + $Inputs.Hashes[$name]) }
  if ($DryRun) {
    Write-Host "[DRYRUN] would copy verified native policy executable/receipt and schema2 manifest to $Directory"
  } else {
    New-Item -ItemType Directory -Path $Directory -ErrorAction Stop | Out-Null
    foreach ($pair in @(@($Inputs.Executable,$executable,'policy_executable'),@($Inputs.Receipt,$receipt,'policy_build_receipt'))) {
      Copy-Item -LiteralPath $pair[0] -Destination $pair[1]
      if ((Get-FileHash -LiteralPath $pair[1]).Hash.ToLowerInvariant() -cne $Inputs.Hashes[$pair[2]]) { throw 'Copied policy hash mismatch' }
    }
    [IO.File]::WriteAllLines($manifest, $lines, [Text.UTF8Encoding]::new($false))
  }
  [pscustomobject]@{ Executable=$executable; Manifest=$manifest }
}

function Enter-NativeImePolicySwitch {
  param([string]$PipeName = 'ddskk-ime-v1', [string]$RegisteredHost, [switch]$DryRun,
        [switch]$IdleConfirmed, [scriptblock]$ConfirmRegisteredHost)
  # This is the host's existing real singleton name, not a new native flag.
  # Never kill a running host to manufacture an idle boundary. An occupied
  # singleton is handed over only with the operator's explicit -IdleConfirmed
  # assertion AND a RegisteredHost identity (graceful SHUTDOWN, never a kill).
  # The optional ConfirmRegisteredHost callback rejects stale configuration on
  # the free path as well as before SHUTDOWN/ownership on the occupied path.
  $name = 'Local\ddskk-engine-host-' + ('\\.\pipe\' + $PipeName).Replace('\','_')
  if ($DryRun) { Write-Host "[DRYRUN] would require idle host and acquire singleton $name before publication"; return $null }
  if ($IdleConfirmed -and $RegisteredHost) {
    # Loaded lazily so copies of this file without the helper keep working.
    . (Join-Path $PSScriptRoot 'live-host-switch.ps1')
    $switchArguments = @{ PipeName = $PipeName; RegisteredHost = $RegisteredHost; IdleConfirmed = $true }
    if ($ConfirmRegisteredHost) { $switchArguments.ConfirmRegisteredHost = $ConfirmRegisteredHost }
    return (Enter-NativeImeGracefulPolicySwitch @switchArguments)
  }
  $gate = [Threading.Mutex]::new($false, $name)
  $owned = $false
  try {
    try { $owned = $gate.WaitOne(0) } catch [Threading.AbandonedMutexException] { $owned = $true }
    if (-not $owned) {
      if ($IdleConfirmed) { throw "Policy switch blocked by the existing host singleton $name; -IdleConfirmed needs the registered host identity (RegisteredHost is empty). No process was stopped" }
      throw "Policy switch blocked by the existing host singleton $name; stop registered host [$RegisteredHost] at an independently established idle boundary, or assert that boundary with -IdleConfirmed for a graceful SHUTDOWN handover. No process was stopped"
    }
    if ($ConfirmRegisteredHost) {
      try { $verdict = @(& { $ErrorActionPreference = 'Stop'; & $ConfirmRegisteredHost $RegisteredHost }) }
      catch { throw "ConfirmRegisteredHost failed before returning ownership: $($_.Exception.Message)" }
      if (@($verdict | Where-Object { $_ -is [bool] -and -not $_ }).Count -gt 0) { throw 'ConfirmRegisteredHost rejected the configuration before returning ownership' }
    }
    return $gate
  } catch {
    if ($owned) { $gate.ReleaseMutex() }
    $gate.Dispose(); throw
  }
}

function Publish-NativeImeCore {
  [CmdletBinding()]
  param([Parameter(Mandatory)][string]$Source,
        [Parameter(Mandatory)][string]$DestinationRoot,
        [Parameter(Mandatory)][string]$RegistryKey,
        [switch]$DryRun)
  $DestinationRoot = [IO.Path]::GetFullPath($DestinationRoot)
  $directory = Join-Path $DestinationRoot ('core-' + (Get-Date -Format 'yyyyMMdd-HHmmss') + '-' + [guid]::NewGuid().ToString('N'))
  $destination = Join-Path $directory 'ddskk-ime-core.dll'
  $manifestPath = Join-Path $directory 'rollback.json'
  if ($DryRun) {
    $components = @(New-NativeImeDeploymentComponents -RegistryKey $RegistryKey -CoreDll $destination)
    Write-Host "[DRYRUN] would copy $Source to $destination"
    Write-Host "[DRYRUN] would save CoreDll component to $manifestPath"
    Write-Host "[DRYRUN] would set $RegistryKey\CoreDll from $(Format-NativeImePointer $components[0].old) to [$destination] (no process restart)"
    return
  }
  $Source = [IO.Path]::GetFullPath($Source)
  if (-not (Test-Path -LiteralPath $Source -PathType Leaf)) { throw "core DLL not found: $Source" }
  Get-Item -LiteralPath $RegistryKey -ErrorAction Stop | Out-Null
  New-Item -ItemType Directory -Path $directory -ErrorAction Stop | Out-Null
  Copy-Item -LiteralPath $Source -Destination $destination -ErrorAction Stop
  $components = @(New-NativeImeDeploymentComponents -RegistryKey $RegistryKey -CoreDll $destination)
  $record = [ordered]@{ schema=2; core_only=$true; registry_key=$RegistryKey
    created_at=(Get-Date).ToString('o'); core=$destination; previous=@{core=$components[0].old}; components=$components }
  $record | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $manifestPath -Encoding UTF8
  # Publish only after the immutable file and rollback manifest are complete.
  New-ItemProperty -LiteralPath $RegistryKey -Name CoreDll -Value $destination -PropertyType String -Force | Out-Null
  Write-Host "CORE: $destination (running applications swap when idle)"
  [pscustomobject]@{CoreDll=$destination; Manifest=$manifestPath}
}
function Restore-NativeImeCore {
  [CmdletBinding()]
  param([Parameter(Mandatory)]$Record, [switch]$DryRun, [switch]$Force)
  if ($Record.schema -ne 2 -or -not $Record.core_only -or -not $Record.registry_key -or
      $null -eq $Record.previous) { throw 'unsupported core rollback manifest' }
  $components = @(Get-NativeImeRollbackComponents -Record $Record)
  $restored = @(Restore-NativeImeComponents -Components $components -DryRun:$DryRun -Force:$Force)
  $action = if ($DryRun) { 'would_restore' } else { 'restored' }
  Write-Host "CORE ROLLBACK: $action=$($restored.Count) (no process restart)"
}
