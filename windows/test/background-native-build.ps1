# Build + run the background-native lane under MSVC into a dedicated output
# directory (target/background-native). No install/registration/registry.
# CMAKE_NINJA_CMCLDEPS_RC=OFF: the MSYS2 cmake on PATH ships no cmcldeps.exe, so
# the Ninja RC rule would otherwise run bare "RC <junk>" and fail with RC1107.
# Usage: powershell -NoProfile -File background-native-build.ps1
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$src = Join-Path $root 'windows'
$out = Join-Path $root 'target\background-native'
$build = Join-Path $out 'build'
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path $vswhere)) { throw "vswhere not found: $vswhere" }
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'no MSVC VC tools installation' }
$devcmd = Join-Path $vs 'Common7\Tools\VsDevCmd.bat'
New-Item -ItemType Directory -Force $out | Out-Null
$targets = 'ddskk-ime-core ddskk-ime ddskk-engine-host tsf-host ddskk-background-dispatcher-test ddskk-engine-protocol-test ddskk-engine-client-test'
$vsinst = Split-Path $vswhere
$cmd = "set `"PATH=%PATH%;$vsinst`" && `"$devcmd`" -arch=x64 -host_arch=x64 >nul && cmake -S `"$src`" -B `"$build`" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_NINJA_CMCLDEPS_RC=OFF && cmake --build `"$build`" --target $targets"
$log = Join-Path $out 'build.log'
$ErrorActionPreference = 'Continue'
& cmd.exe /D /C $cmd *> $log
$ErrorActionPreference = 'Stop'
$buildExit = $LASTEXITCODE
Get-Content $log -Tail 15
if ($buildExit -ne 0) { Write-Output "BUILD_FAILED exit=$buildExit"; exit $buildExit }
$ErrorActionPreference = 'Continue'
$results = [ordered]@{}
foreach ($t in 'ddskk-background-dispatcher-test', 'ddskk-engine-protocol-test', 'ddskk-engine-client-test') {
  $exe = Get-ChildItem -Recurse -Path $build -Filter "$t.exe" | Select-Object -First 1
  # Existing client/protocol CTests need their isolated private pipe env.
  $txt = if ($t -eq 'ddskk-background-dispatcher-test') { & $exe.FullName 2>&1 | Out-String }
         else { & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $src 'test/run-isolated-test.ps1') -Executable $exe.FullName 2>&1 | Out-String }
  $results[$t] = @{ exit = $LASTEXITCODE; output = $txt.Trim() }
  Write-Output "$t exit=$LASTEXITCODE"; Write-Output $txt.Trim()
}
$neg = @{}
foreach ($n in 'publish-on-poll', 'drop-commit', 'skip-barrier', 'ui-ignore-valid') {
  $exe = Get-ChildItem -Recurse -Path $build -Filter 'ddskk-background-dispatcher-test.exe' | Select-Object -First 1
  $txt = & $exe.FullName "--negative=$n" 2>&1 | Out-String
  $neg[$n] = @{ exit = $LASTEXITCODE; output = $txt.Trim() }
  Write-Output "negative $n exit=$LASTEXITCODE (must be nonzero)"
}
function Sha($p) { (Get-FileHash -Algorithm SHA256 -LiteralPath $p).Hash.ToLower() }
$srcFiles = 'src\background_dispatcher.h', 'src\background_dispatcher.cpp', 'src\background_input.h', 'src\background_input.cpp',
  'src\background_engine_backend.h', 'src\text_service.h', 'src\text_service.cpp', 'src\engine_client.h', 'src\engine_client.cpp',
  'src\engine_protocol.cpp', 'test\background_dispatcher_test.cpp', 'CMakeLists.txt'
$outs = Get-ChildItem -Recurse -Path $build -Include 'ddskk-ime-core.dll', 'ddskk-ime.dll', 'ddskk-engine-host.exe', 'tsf-host.exe', 'ddskk-background-dispatcher-test.exe'
$cl = (& cmd.exe /D /C "`"$devcmd`" -arch=x64 -host_arch=x64 >nul && cl 2>&1" | Select-Object -First 1)
$receipt = [ordered]@{
  lane = 'windows-native'
  build_exit = $buildExit
  toolchain = @{ vs = $vs; cl = "$cl"; cmake_targets = $targets }
  commands = @($cmd)
  sources = @($srcFiles | ForEach-Object { @{ path = $_; sha256 = (Sha (Join-Path $src $_)) } })
  outputs = @($outs | ForEach-Object { @{ path = $_.FullName.Substring($root.Length + 1); sha256 = (Sha $_.FullName) } })
  tests = $results
  negative_controls = $neg
}
$receipt | ConvertTo-Json -Depth 6 | Set-Content -Encoding utf8 (Join-Path $out 'receipt.json')
