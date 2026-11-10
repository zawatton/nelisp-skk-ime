[CmdletBinding()]
param([string]$BundleDirectory, [string]$Runtime, [string]$ArtifactDirectory = 'build/policy-deployment/checks')
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
. (Join-Path $PSScriptRoot '../scripts/core-deployment.ps1')
if (-not $BundleDirectory) { $BundleDirectory = Get-Content (Join-Path $root 'build/policy-selector/final-bundle.path') -Raw }
if (-not $Runtime) { $Runtime = (Get-Content (Join-Path $root '../nelisp-skk-ime/target/current-3f-stalls-20261025/components.json') -Raw | ConvertFrom-Json).settings.EngineExecutable }
$run = Join-Path ([IO.Path]::GetFullPath((Join-Path $root $ArtifactDirectory))) ([guid]::NewGuid().ToString('N'))
[void](New-Item -ItemType Directory -Path $run)
$key = 'HKCU:\Software\NativeIME-test-deploy-' + [guid]::NewGuid().ToString('N')
$native = Join-Path $BundleDirectory 'host-policy-native.exe'
$receipt = Join-Path $BundleDirectory 'host-policy-native.build.json'
$hostExe = Join-Path $BundleDirectory 'ddskk-engine-host.exe'
$checks = 0; $rejections = 0; $fake = $null
function Require([bool]$value, [string]$name) { if (-not $value) { throw "FAIL $name" }; $script:checks++ }
function Reject([scriptblock]$body, [string]$name) {
  $failed = $false
  try { & $body | Out-Null } catch { $failed = $true }
  Require $failed $name; $script:rejections++
}
try {
  $inputs = Get-NativeImePolicyInputs -Executable $native -HostExecutable $hostExe -RuntimeExecutable $Runtime -Repository $root
  Require ($inputs.Hashes.policy_executable -ceq (Get-FileHash $native).Hash.ToLowerInvariant()) 'verified executable hash'
  $dryDirectory = Join-Path $run dry
  $preview = Copy-NativeImePolicy -Inputs $inputs -Directory $dryDirectory -DryRun
  Require (-not (Test-Path $dryDirectory)) 'dry run creates no files'
  $copied = Copy-NativeImePolicy -Inputs $inputs -Directory (Join-Path $run copied)
  $lines = @(Get-Content $copied.Manifest)
  Require ($lines.Count -eq 9 -and $lines[0] -ceq 'schema=2') 'exact schema2 nine fields'
  Require ((Get-FileHash $copied.Executable).Hash -ceq (Get-FileHash $native).Hash) 'immutable native copy'
  Reject { Copy-NativeImePolicy -Inputs $inputs -Directory (Join-Path $run copied) } 'existing directory rejected'
  $badReceipt = Join-Path $run bad.build.json
  foreach ($field in 'protocol','canonical_source_sha256','executable_sha256','compiler_sha256') {
    $record = Get-Content $receipt -Raw | ConvertFrom-Json
    $record.$field = 'invalid'
    $record | ConvertTo-Json -Depth 8 | Set-Content $badReceipt
    Reject { Get-NativeImePolicyInputs -Executable $native -Receipt $badReceipt -HostExecutable $hostExe -RuntimeExecutable $Runtime -Repository $root } "receipt mismatch $field"
  }
  $badExe = Join-Path $run bad.exe
  Copy-Item $native $badExe
  $stream = [IO.File]::OpenWrite($badExe); $stream.Position = $stream.Length; $stream.WriteByte(0); $stream.Dispose()
  Reject { Get-NativeImePolicyInputs -Executable $badExe -Receipt $receipt -HostExecutable $hostExe -RuntimeExecutable $Runtime -Repository $root } 'independent executable corruption'
  $unsupported = Join-Path $run old-host.exe
  [IO.File]::WriteAllText($unsupported, 'unsupported private fake host')
  Reject { Get-NativeImePolicyInputs -Executable $native -HostExecutable $unsupported -RuntimeExecutable $Runtime -Repository $root } 'unsupported registered host rejected'
  # Corruption after validation must also be caught by the copy verification.
  $changedInputs = [pscustomobject]@{ Executable=$badExe; Receipt=$receipt; Hashes=$inputs.Hashes }
  Reject { Copy-NativeImePolicy -Inputs $changedInputs -Directory (Join-Path $run corrupt-copy) } 'copy hash control rejects changed source'
  [void](New-Item -Path $key)
  foreach ($name in 'EngineExecutable','CoreDll','SettingsExe','UserJisyoPath','DictionaryFiles') {
    [void](New-ItemProperty -Path $key -Name $name -Value ('sentinel-' + $name) -PropertyType String)
  }
  $components = @(New-NativeImeDeploymentComponents -RegistryKey $key -HostPolicyExecutable $copied.Executable -HostPolicyBundleManifest $copied.Manifest)
  Require ($components.Count -eq 2 -and @($components | Where-Object { $null -eq $_.old }).Count -eq 2) 'rollback captures absent policy pointers only'
  foreach ($entry in $components) { [void](New-ItemProperty -Path $key -Name $entry.name -Value $entry.new -PropertyType String) }
  Restore-NativeImeComponents -Components $components -DryRun | Out-Null
  Require ((Get-NativeImePointer $key HostPolicyExecutable) -ceq $copied.Executable) 'rollback dry run has no writes'
  Restore-NativeImeComponents -Components $components | Out-Null
  Require ($null -eq (Get-NativeImePointer $key HostPolicyExecutable) -and $null -eq (Get-NativeImePointer $key HostPolicyBundleManifest)) 'rollback restores absence exactly'
  [void](New-ItemProperty -Path $key -Name HostPolicyExecutable -Value '' -PropertyType String)
  [void](New-ItemProperty -Path $key -Name HostPolicyBundleManifest -Value 'previous.manifest' -PropertyType String)
  $components = @(New-NativeImeDeploymentComponents -RegistryKey $key -HostPolicyExecutable $copied.Executable -HostPolicyBundleManifest $copied.Manifest)
  foreach ($entry in $components) { Set-ItemProperty -Path $key -Name $entry.name -Value $entry.new }
  Restore-NativeImeComponents -Components $components | Out-Null
  Require ((Get-NativeImePointer $key HostPolicyExecutable) -ceq '' -and (Get-NativeImePointer $key HostPolicyBundleManifest) -ceq 'previous.manifest') 'rollback preserves empty and present values'
  Set-ItemProperty $key HostPolicyExecutable 'later-policy.exe'
  Restore-NativeImeComponents -Components @($components[0]) | Out-Null
  Require ((Get-NativeImePointer $key HostPolicyExecutable) -ceq 'later-policy.exe') 'stale rollback preserves newer policy selection'
  Set-ItemProperty $key HostPolicyExecutable ''
  $wrong = [pscustomobject]@{ component='HostPolicyExecutable'; path=$key; name='EngineExecutable'; old='wrong'; new='sentinel-EngineExecutable' }
  Reject { Restore-NativeImeComponents -Components @($wrong) } 'rollback exact value allowlist'
  $wrong = [pscustomobject]@{ component='CoreDll'; path=$key; name='HostPolicyExecutable'; old='wrong'; new='' }
  Reject { Restore-NativeImeComponents -Components @($wrong) } 'rollback alias cannot reach policy value'
  foreach ($name in 'EngineExecutable','CoreDll','SettingsExe','UserJisyoPath','DictionaryFiles') {
    Require ((Get-NativeImePointer $key $name) -ceq ('sentinel-' + $name)) "unrelated setting preserved $name"
  }
  $pipe = 'policy-deploy-' + [guid]::NewGuid().ToString('N')
  $mutexName = 'Local\ddskk-engine-host-' + ('\\.\pipe\' + $pipe).Replace('\','_')
  $child = '$m=[Threading.Mutex]::new($true,''' + $mutexName + '''); [Console]::WriteLine(''READY''); [Console]::ReadLine() | Out-Null; $m.ReleaseMutex(); $m.Dispose()'
  $psi = [Diagnostics.ProcessStartInfo]::new('pwsh', '-NoProfile -EncodedCommand ' + [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($child)))
  $psi.UseShellExecute=$false; $psi.CreateNoWindow=$true; $psi.RedirectStandardInput=$true; $psi.RedirectStandardOutput=$true
  $fake = [Diagnostics.Process]::Start($psi)
  $ready = $fake.StandardOutput.ReadLineAsync()
  Require ($ready.Wait(5000) -and $ready.Result -ceq 'READY') 'owned fake host holds singleton'
  Reject { Enter-NativeImePolicySwitch -PipeName $pipe } 'running host blocks publication'
  Enter-NativeImePolicySwitch -PipeName $pipe -DryRun | Out-Null
  Require (-not $fake.HasExited) 'dry run leaves owned fake host running'
  $fake.StandardInput.WriteLine('exit'); $fake.StandardInput.Flush()
  Require ($fake.WaitForExit(5000)) 'owned fake host exits gracefully'
  $gate = Enter-NativeImePolicySwitch -PipeName $pipe
  Require ($null -ne $gate) 'idle singleton acquired'
  $gate.ReleaseMutex(); $gate.Dispose()
  # Run the production pointer/rollback-receipt block against this hive only.
  $deployPath = Join-Path $PSScriptRoot '../scripts/deploy-live.ps1'
  $text = Get-Content $deployPath -Raw
  $tokens=$null; $errors=$null
  $ast = [Management.Automation.Language.Parser]::ParseFile($deployPath,[ref]$tokens,[ref]$errors)
  foreach ($name in 'Write-Step','Set-NativeImeValue','Set-ClsidDefault') {
    $definition = $ast.Find({ param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq $name },$true)
    . ([scriptblock]::Create($definition.Extent.Text))
  }
  $start = $text.IndexOf('$manifestDir ='); $end = $text.IndexOf('# 6. Restart',$start)
  $pointerBlock = [scriptblock]::Create($text.Substring($start,$end-$start))
  $NativeImeKey=$key; $ClsidKey=Join-Path $key CLSID; $UserRunKey=Join-Path $key Run; $SumiRunValue='private'
  $verifiedHost=$hostExe
  $Dll=$false; $HostExe=$false; $Engine=$false; $Indicator=$false; $DryRun=$false
  $PolicyExecutable=$native; $policySelection=$copied; $runtimeDest=$null
  $dllDest=$null; $hostDest=$null; $snapshotDir=$null; $indicatorDest=$null
  $BinDir=Join-Path $run published; $SnapshotRoot=Join-Path $run snapshot
  . $pointerBlock
  $published = Get-Content $manifestPath -Raw | ConvertFrom-Json
  Require ($published.components.Count -eq 2 -and $published.components[0].component -ceq 'HostPolicyExecutable') 'production pointer block snapshots only selected policy values'
  Require ((Get-NativeImePointer $key HostPolicyExecutable) -ceq $copied.Executable -and (Get-NativeImePointer $key EngineExecutable) -ceq 'sentinel-EngineExecutable') 'production pointer block preserves conversion executable'
  Restore-NativeImeComponents -Components $published.components | Out-Null
  Require ((Get-NativeImePointer $key HostPolicyExecutable) -ceq '' -and (Get-NativeImePointer $key HostPolicyBundleManifest) -ceq 'previous.manifest') 'production receipt rollback restores exact presence'
  $hostExe=$verifiedHost
  # Execute the real wrapper in dry-run mode against a disposable hive, with
  # concrete final host/runtime/source inputs; no wrapper mutation is mocked.
  $savedKey = $env:NATIVEIME_REGISTRY_KEY
  $savedLocal = $env:LOCALAPPDATA
  try {
    $env:NATIVEIME_REGISTRY_KEY = $key.Substring(6)
    $env:LOCALAPPDATA = Join-Path $run local
    Set-ItemProperty $key EngineHost $hostExe
    Set-ItemProperty $key EngineExecutable $Runtime
    Set-ItemProperty $key Repository $root
    $output = @(& pwsh -NoProfile -File (Join-Path $PSScriptRoot '../scripts/deploy-live.ps1') -PolicyExecutable $native -DryRun 2>&1) -join "`n"
    Require ($LASTEXITCODE -eq 0 -and $output.Contains('HostPolicyBundleManifest') -and $output.Contains('HostPolicyExecutable')) 'real policy-only wrapper dry-run snapshot'
    Require (-not (Test-Path $env:LOCALAPPDATA)) 'wrapper dry run creates no directory'
    Require ((Get-NativeImePointer $key HostPolicyExecutable) -ceq '') 'wrapper dry run leaves registry unchanged'
    $output = @(& pwsh -NoProfile -File (Join-Path $PSScriptRoot '../scripts/deploy-live.ps1') -PolicyExecutable $native -HostExe -Runtime -RuntimeExecutable $Runtime -PreparedRepository $root -BuildDirectory $BundleDirectory -DryRun 2>&1) -join "`n"
    Require ($LASTEXITCODE -eq 0 -and $output.Contains('EngineExecutable') -and $output.Contains('HostPolicyBundleManifest')) 'combined host runtime policy dry-run concrete inputs'
    Require (-not (Test-Path $env:LOCALAPPDATA)) 'combined dry run creates no directory'
  } finally { $env:NATIVEIME_REGISTRY_KEY=$savedKey; $env:LOCALAPPDATA=$savedLocal }
  Write-Output "PASS policy deployment checks=$checks negative_controls=$rejections artifacts=$run"
} finally {
  if ($fake -and -not $fake.HasExited) { $fake.Kill(); $fake.WaitForExit() }
  Remove-Item -LiteralPath $key -Recurse -Force -ErrorAction SilentlyContinue
}
