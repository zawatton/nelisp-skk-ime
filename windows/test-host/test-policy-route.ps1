[CmdletBinding()]
param([string]$BuildDirectory = 'build/policy-selector')
$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
$output = [IO.Path]::GetFullPath((Join-Path $root $BuildDirectory))
if (-not $output.StartsWith(($root + '\build\'), [StringComparison]::OrdinalIgnoreCase)) {
  throw 'Dedicated output must be under this checkout build directory'
}
[void](New-Item -ItemType Directory -Path $output -Force)
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$installation = & $vswhere -latest -property installationPath
if (-not $installation) { throw 'MSVC installation required' }
$vcvars = Join-Path $installation 'VC/Auxiliary/Build/vcvarsall.bat'
$source = Join-Path $PSScriptRoot 'policy_route_unit.cpp'
$exe = Join-Path $output 'policy-route-unit.exe'
$command = 'call "' + $vcvars + '" x64 >nul && cl /nologo /std:c++20 /EHsc /W4 /utf-8 /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /DNOMINMAX "' + $source + '" /Fe:"' + $exe + '" /Fo:"' + (Join-Path $output 'policy-route-unit.obj') + '" /link advapi32.lib'
& cmd /d /c $command
if ($LASTEXITCODE -ne 0) { throw 'Policy route test build failed' }
& python (Join-Path $PSScriptRoot 'host-test-process-guard.py') run --root $root -- $exe
if ($LASTEXITCODE -ne 0) { throw 'Policy route test failed' }
