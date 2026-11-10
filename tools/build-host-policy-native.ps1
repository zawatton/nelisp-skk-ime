#requires -Version 7.0
param(
  [string]$OutputDirectory,
  [string]$NelispRoot,
  [string]$PolicySource,
  [string]$Emacs = 'emacs',
  [string]$CC = 'gcc'
)
$ErrorActionPreference = 'Stop'
$repository = Split-Path $PSScriptRoot -Parent
if (!$OutputDirectory) { $OutputDirectory = Join-Path $repository 'target/policy-native' }
if (!$NelispRoot) { $NelispRoot = Join-Path $repository '../nelisp' }
if (!$PolicySource) { $PolicySource = Join-Path $repository 'engine/host-policy.el' }
$OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory)
$NelispRoot = [IO.Path]::GetFullPath($NelispRoot)
$PolicySource = [IO.Path]::GetFullPath($PolicySource)
$revision = (& git -C $NelispRoot rev-parse HEAD).Trim()
if ($LASTEXITCODE -ne 0 -or $revision -ne '3f82929d3ef475682c413ea442353286a7b26cd2') {
  throw "Unsupported NeLisp compiler revision: $revision"
}
New-Item -ItemType Directory -Force $OutputDirectory | Out-Null
$publishDirectory = $OutputDirectory
# Build in a fresh directory: a rejected input must preserve the last pair.
$OutputDirectory = Join-Path $publishDirectory ('.build-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory $OutputDirectory | Out-Null
$executable = Join-Path $OutputDirectory 'host-policy-native.exe'
$manifest = Join-Path $OutputDirectory 'host-policy-native.build.json'
$previousOutput = $env:HOST_POLICY_NATIVE_OUTPUT
$previousSource = $env:HOST_POLICY_NATIVE_SOURCE
$previousNelisp = $env:NELISP_ROOT
try {
  $env:HOST_POLICY_NATIVE_OUTPUT = $OutputDirectory
  $env:HOST_POLICY_NATIVE_SOURCE = $PolicySource
  $env:NELISP_ROOT = $NelispRoot
  & $Emacs -Q --batch -l (Join-Path $repository 'engine/host-policy-native-build.el') *> (Join-Path $OutputDirectory 'compile.log')
  if ($LASTEXITCODE -ne 0) { throw "AOT compilation failed; see $OutputDirectory/compile.log" }
} finally {
  $env:HOST_POLICY_NATIVE_OUTPUT = $previousOutput
  $env:HOST_POLICY_NATIVE_SOURCE = $previousSource
  $env:NELISP_ROOT = $previousNelisp
}
& $CC -Os -nostdlib -fno-stack-protector '-Wl,--entry=mainCRTStartup' '-Wl,--subsystem,console' `
  (Join-Path $repository 'windows/host/host-policy-native-entry.c') `
  (Join-Path $OutputDirectory 'host-policy-native.o') -lkernel32 -o $executable *> (Join-Path $OutputDirectory 'link.log')
if ($LASTEXITCODE -ne 0) { throw "Native link failed; see $OutputDirectory/link.log" }
function Hash([string]$Path) { (Get-FileHash -Algorithm SHA256 -LiteralPath $Path).Hash.ToLowerInvariant() }
$inputs = @()
$compilerPaths = Get-Content -Raw (Join-Path $OutputDirectory 'compiler-inputs.json') | ConvertFrom-Json
foreach ($path in $compilerPaths) {
  $inputs += @{path = [IO.Path]::GetRelativePath($NelispRoot, $path); sha256 = (Hash $path)}
}
$buildInputs = @()
foreach ($relative in @('engine/host-policy-native.el', 'engine/host-policy-native-build.el',
                        'windows/host/host-policy-native-entry.c', 'tools/build-host-policy-native.ps1')) {
  $buildInputs += @{path = $relative; sha256 = (Hash (Join-Path $repository $relative))}
}
$protocol = 'HP2/1;ready=4850322052454144590a;request=23;reply=19;id=11x6be-u64;kind=1..12;flags=0..2;scalar=3x6be;lf=10'
$protocolHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($protocol))).ToLowerInvariant()
$compilerSummary = ($inputs | Sort-Object path | ForEach-Object { $_.path + ':' + $_.sha256 }) -join "`n"
$compilerHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($compilerSummary))).ToLowerInvariant()
@{schema = 'host-policy-native-build-v1'; protocol = 'HP2'; protocol_contract = $protocol; protocol_sha256 = $protocolHash;
  canonical_source_sha256 = (Hash $PolicySource); compiler_revision = $revision; compiler_sha256 = $compilerHash; compiler_inputs = $inputs;
  build_inputs = $buildInputs; executable = 'host-policy-native.exe'; executable_sha256 = (Hash $executable);
  object_sha256 = (Hash (Join-Path $OutputDirectory 'host-policy-native.o'));
  cc = (& $CC --version | Select-Object -First 1)} | ConvertTo-Json -Depth 6 | Set-Content -Encoding utf8 $manifest
foreach ($artifact in Get-ChildItem -LiteralPath $OutputDirectory -File | Where-Object Name -ne 'host-policy-native.build.json') {
  Copy-Item -LiteralPath $artifact.FullName -Destination $publishDirectory -Force
}
Copy-Item -LiteralPath $manifest -Destination $publishDirectory -Force
Write-Output "HOST_POLICY_NATIVE_BUILD_OK $(Join-Path $publishDirectory 'host-policy-native.exe')"
