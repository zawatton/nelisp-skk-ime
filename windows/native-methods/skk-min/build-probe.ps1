# Builds probe.exe (MSVC x64). Usage: build-probe.ps1 OUT_DIR
param([Parameter(Mandatory)][string]$OutDir)
$vs = if ($env:VSINSTALLDIR) { $env:VSINSTALLDIR } else { "C:\Program Files\Microsoft Visual Studio\2022\Community\" }
$bat = Join-Path $vs "VC\Auxiliary\Build\vcvars64.bat"
$tmp = Join-Path $OutDir "mkprobe.bat"
@("@echo off", "call `"$bat`" >nul", "cd /d `"$OutDir`"",
  "cl /nologo /O1 /Fo:probe.obj /Fe:probe.exe `"$(Join-Path $PSScriptRoot 'probe.c')`"") | Set-Content -Encoding ascii $tmp
cmd /c $tmp 2>&1 | Select-Object -Last 6
Remove-Item $tmp -ErrorAction SilentlyContinue
if (-not (Test-Path (Join-Path $OutDir "probe.exe"))) { exit 1 }
