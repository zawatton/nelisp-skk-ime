<#
.SYNOPSIS
  Native (in-process) method backend through the private TSF harness.

.DESCRIPTION
  echo-stub      the test stub method DLL is selected through the private
                 settings key (InputMethodBackend=native); typing "a b c"
                 shows the echoed text and no runtime engine is involved.
  missing-module InputMethodModule points at a file that does not exist: the
                 backend stays disconnected, nothing is echoed and the host
                 application does not crash (harness exits cleanly).
  per-app        the module is set only under <key>\Apps\tsf-host.exe (global
                 backend stays runtime): typing gives the native output.
  per-app-other-exe  negative control: the per-app key names another
                 executable, so the global runtime backend is used.
  Never touches the live settings key; run-harness.ps1 uses a private one.
#>
[CmdletBinding()]
param(
  [Parameter(Mandatory)][string]$BuildDirectory,
  [Parameter(Mandatory)][string]$EngineExecutablePath,
  [Parameter(Mandatory)][string]$RepositoryPath,
  [string]$LogDirectory = ''
)
$ErrorActionPreference = 'Stop'
$utf8 = New-Object Text.UTF8Encoding($false)
[Console]::OutputEncoding = $utf8
$harness = Join-Path $PSScriptRoot 'run-harness.ps1'
$bin = [IO.Path]::GetFullPath($BuildDirectory)
if (-not $LogDirectory) { $LogDirectory = Join-Path $PSScriptRoot '..\..\target\native-method' }
$LogDirectory = [IO.Path]::GetFullPath($LogDirectory)
New-Item -ItemType Directory -Force $LogDirectory | Out-Null

function Invoke-Case([string]$name, [string]$module, [string]$perAppExe = '') {
  $ErrorActionPreference = 'Continue'
  $env:DDSKK_HARNESS_DLL_PATH = Join-Path $bin 'ddskk-ime.dll'
  $env:NELISP_IME_ENGINE = 'quail'  # the host needs some loadable engine; the native method ignores it
  $arguments = @('-NoProfile','-ExecutionPolicy','Bypass','-File',$harness,
    '-Script','WAIT500 a b c SETTLE3000:END',
    '-EngineHostPath',(Join-Path $bin 'ddskk-engine-host.exe'),
    '-EngineExecutablePath',$EngineExecutablePath,
    '-RepositoryPath',[IO.Path]::GetFullPath($RepositoryPath),
    '-TsfHostExe',(Join-Path $bin 'tsf-host.exe'),
    '-CoreDllPath',(Join-Path $bin 'ddskk-ime-core.dll'),
    '-DebugLog')
  if ($perAppExe) { $arguments += @('-PerAppNativeModule',$module,'-PerAppExe',$perAppExe) }
  else { $arguments += @('-NativeMethodModule',$module) }
  $lines = @(& powershell @arguments 2>&1 | ForEach-Object { "$_" })
  $log = Join-Path $LogDirectory "native-method-$name.log"
  [IO.File]::WriteAllLines($log, $lines, $utf8)
  return @{ Lines=$lines; Exit=$LASTEXITCODE; Log=$log }
}

$failed = 0
$ok = Invoke-Case 'echo-stub' (Join-Path $bin 'nativeime-stub-method.dll')
$final = ($ok.Lines | Where-Object { $_ -match '^AFTER END ' } | Select-Object -Last 1)
if ($ok.Exit -eq 0 -and $final -match 'AFTER END BUF=\[abc\]') { Write-Host "PASS native/echo-stub  $final" }
else { $failed++; Write-Host "FAIL native/echo-stub exit=$($ok.Exit) final=[$final] log=$($ok.Log)" }

$bad = Invoke-Case 'missing-module' (Join-Path $bin 'does-not-exist.dll')
$final = ($bad.Lines | Where-Object { $_ -match '^AFTER END ' } | Select-Object -Last 1)
if ($bad.Exit -eq 0 -and $final -and $final -notmatch 'abc') { Write-Host "PASS native/missing-module  $final" }
else { $failed++; Write-Host "FAIL native/missing-module exit=$($bad.Exit) final=[$final] log=$($bad.Log)" }

# Per-application selection: the module is configured only under
# <key>\Apps\<exe> while the global backend stays runtime.
$stub = Join-Path $bin 'nativeime-stub-method.dll'
$app = Invoke-Case 'per-app' $stub 'tsf-host.exe'
$final = ($app.Lines | Where-Object { $_ -match '^AFTER END ' } | Select-Object -Last 1)
if ($app.Exit -eq 0 -and $final -match 'AFTER END BUF=\[abc\]') { Write-Host "PASS native/per-app  $final" }
else { $failed++; Write-Host "FAIL native/per-app exit=$($app.Exit) final=[$final] log=$($app.Log)" }

# Negative control: the per-app key names another executable, so this process
# uses the global (runtime) backend and must not get the native echo.
$other = Invoke-Case 'per-app-other-exe' $stub 'notepad.exe'
$final = ($other.Lines | Where-Object { $_ -match '^AFTER END ' } | Select-Object -Last 1)
if ($other.Exit -eq 0 -and $final -and $final -notmatch 'BUF=\[abc\]') { Write-Host "PASS native/per-app-other-exe (detected)  $final" }
else { $failed++; Write-Host "FAIL native/per-app-other-exe NOT detected exit=$($other.Exit) final=[$final] log=$($other.Log)" }

if ($failed) { Write-Host "RESULT FAIL ($failed case(s))"; exit 1 }
Write-Host 'RESULT PASS'
exit 0
