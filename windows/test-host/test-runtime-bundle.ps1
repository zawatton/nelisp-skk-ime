[CmdletBinding()]
param([Parameter(Mandatory)][string]$Runtime,
      [Parameter(Mandatory)][string]$ArtifactDirectory)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot '../scripts/runtime-bundle.ps1')
. (Join-Path $PSScriptRoot '../scripts/core-deployment.ps1')
$run = Join-Path ([IO.Path]::GetFullPath($ArtifactDirectory)) ([guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $run | Out-Null
$checks = 0
function Check([bool]$Value, [string]$Message) {
  if (-not $Value) { throw $Message }; $script:checks++
}
function Reject([scriptblock]$Operation, [string]$Message) {
  $rejected = $false
  try { & $Operation | Out-Null } catch { $rejected = $true }
  Check $rejected $Message
}
$files = @(Get-NativeImeRuntimeFiles -Executable $Runtime)
Check ($files.Count -eq 3) 'real runtime has complete companions'
$source = Join-Path $run 'source'
New-Item -ItemType Directory -Path $source | Out-Null
foreach ($suffix in @('', '.cold', '.native-startup.el')) {
  [IO.File]::WriteAllText((Join-Path $source ('custom.exe' + $suffix)), 'fixture' + $suffix)
}
$executable = Join-Path $source 'custom.exe'
$destination = Join-Path $run 'bundle'
$published = Copy-NativeImeRuntime -Executable $executable -Directory $destination -SourceRevision 'fixture'
$manifest = Join-Path $destination 'runtime.json'
Check (@(Get-NativeImeRuntimeFiles -Executable $published -Manifest $manifest).Count -eq 3) 'copied manifest validates all files'
Reject { Copy-NativeImeRuntime -Executable $executable -Directory $destination } 'immutable directory was overwritten'
Reject { Get-NativeImeRuntimeFiles -Executable $published -ExpectedSha256 ('0' * 64) } 'bad exe hash accepted'
Add-Content -LiteralPath ($published + '.cold') -Value 'corrupted'
Reject { Get-NativeImeRuntimeFiles -Executable $published -Manifest $manifest } 'bad companion hash accepted'
Remove-Item -LiteralPath ($published + '.native-startup.el')
Reject { Get-NativeImeRuntimeFiles -Executable $published } 'missing companion accepted'
$preview = Join-Path $run 'preview'
Copy-NativeImeRuntime -Executable $executable -Directory $preview -DryRun | Out-Null
Check (-not (Test-Path -LiteralPath $preview)) 'dry run created destination'
$key = 'HKCU:\Software\NativeIME-test-runtime-' + [guid]::NewGuid().ToString('N')
try {
  New-Item -Path $key -Force | Out-Null
  New-ItemProperty -Path $key -Name Repository -Value 'preserved' | Out-Null
  New-ItemProperty -Path $key -Name EngineExecutable -Value 'old.exe' | Out-Null
  $components = @(New-NativeImeDeploymentComponents -RegistryKey $key -EngineExecutable 'new.exe')
  Check ($components.Count -eq 1 -and $components[0].name -eq 'EngineExecutable') 'runtime write set expanded'
  Set-ItemProperty -Path $key -Name EngineExecutable -Value 'new.exe'
  Restore-NativeImeComponents -Components $components | Out-Null
  Check ((Get-NativeImePointer $key 'EngineExecutable') -eq 'old.exe') 'runtime rollback failed'
  Check ((Get-NativeImePointer $key 'Repository') -eq 'preserved') 'repository changed'
} finally { Remove-Item -LiteralPath $key -Recurse -Force }
foreach ($name in 'deploy-live.ps1','rollback-live.ps1','runtime-bundle.ps1') {
  $tokens=$null; $errors=$null
  [void][Management.Automation.Language.Parser]::ParseFile((Join-Path $PSScriptRoot "../scripts/$name"), [ref]$tokens, [ref]$errors)
  Check ($errors.Count -eq 0) "Parse errors: $name"
}
$oldRuntime = $env:NELISP_BIN
try {
  $env:NELISP_BIN = $executable
  $script = Join-Path $PSScriptRoot '../scripts/deploy-live.ps1'
  $output = & $script -Runtime -DryRun 6>&1 | Out-String
  Check ($output.Contains('EngineExecutable') -and $output.Contains('runtime\nelisp.exe')) 'runtime dry run missing narrow deployment'
  $env:NELISP_BIN = Join-Path $run 'missing.exe'
  & $script -Runtime -RuntimeExecutable $executable -DryRun | Out-Null
  $checks++
} finally { $env:NELISP_BIN = $oldRuntime }
Write-Output "PASS runtime bundle checks=$checks (complete files, hash/missing controls, overrides, private rollback, dry run)"
