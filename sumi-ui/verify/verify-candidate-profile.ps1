param(
  [string]$IndicatorExe = (Join-Path $PSScriptRoot '../target/sumi-skk-ui.exe'),
  [string]$OutputDirectory = '',
  [switch]$ExpectReconstruction,
  [ValidateSet('direct','notify','poll')][string]$Transport = 'direct'
)
$ErrorActionPreference = 'Stop'
$id = [guid]::NewGuid().ToString('N')
if (!$OutputDirectory) { $OutputDirectory = Join-Path $env:TEMP "SumiCandidate-$id" }
$dir = [IO.Path]::GetFullPath($OutputDirectory)
$key = "Software\NativeIME-Tests\SumiCandidate-$id"
$reg = "HKCU:\$key"
$names = @('NATIVEIME_REGISTRY_KEY','DDSKK_SETTINGS_KEY','DDSKK_PIPE_NAME','NELISP_IME_INPUT_RULES','NELISP_IME_KEYMAP_FILE','SUMI_CANDIDATE_PROFILE_ID','SUMI_CANDIDATE_PROFILE_TRANSPORT','PATH')
$saved = @{}
foreach ($name in $names) { $saved[$name] = [Environment]::GetEnvironmentVariable($name, 'Process') }
$proc = $null
function Invoke-CandidateProbe([string]$Exe, [string]$Stdout, [string]$Stderr, [int]$TimeoutMs) {
  # Start-Process can lose ExitCode for short GUI processes in Windows
  # PowerShell 5.1. Own the native process handle through exit and stream drain.
  $start = New-Object System.Diagnostics.ProcessStartInfo
  $start.FileName = $Exe
  $start.Arguments = '--candidate-profile'
  $start.UseShellExecute = $false
  $start.CreateNoWindow = $true
  $start.WindowStyle = [Diagnostics.ProcessWindowStyle]::Hidden
  $start.RedirectStandardOutput = $true
  $start.RedirectStandardError = $true
  $start.StandardOutputEncoding = New-Object Text.UTF8Encoding($false)
  $start.StandardErrorEncoding = New-Object Text.UTF8Encoding($false)
  $script:proc = New-Object System.Diagnostics.Process
  $script:proc.StartInfo = $start
  $started = $false
  try {
    if (!$script:proc.Start()) { throw 'Candidate process did not start' }
    $started = $true
    $ownedPid = $script:proc.Id
    $ownedHandle = $script:proc.Handle
    $stdoutTask = $script:proc.StandardOutput.ReadToEndAsync()
    $stderrTask = $script:proc.StandardError.ReadToEndAsync()
    if (!$script:proc.WaitForExit($TimeoutMs)) { throw "Owned candidate probe $ownedPid timed out" }
    $nativeExitCode = $script:proc.ExitCode
    if (!$stdoutTask.Wait(5000) -or !$stderrTask.Wait(5000)) { throw 'Candidate output drain timed out' }
    [IO.File]::WriteAllText($Stdout, $stdoutTask.Result, (New-Object Text.UTF8Encoding($false)))
    [IO.File]::WriteAllText($Stderr, $stderrTask.Result, (New-Object Text.UTF8Encoding($false)))
    return [pscustomobject]@{ PID=$ownedPid; ExitCode=$nativeExitCode; HasExited=$script:proc.HasExited; HandleRetained=($ownedHandle -ne [IntPtr]::Zero) }
  } finally {
    if ($started -and !$script:proc.HasExited) { $script:proc.Kill(); $script:proc.WaitForExit(5000) | Out-Null }
    $script:proc.Dispose()
    $script:proc = $null
  }
}
try {
  New-Item -ItemType Directory -Path $dir -Force | Out-Null
  $env:NATIVEIME_REGISTRY_KEY = $key
  $env:DDSKK_SETTINGS_KEY = $key
  $env:DDSKK_PIPE_NAME = "\\.\pipe\SumiCandidate-$id"
  $env:NELISP_IME_INPUT_RULES = Join-Path $dir "$id-input-rules.conf"
  $env:NELISP_IME_KEYMAP_FILE = Join-Path $dir "$id-keymap.conf"
  $env:SUMI_CANDIDATE_PROFILE_ID = $id
  $env:SUMI_CANDIDATE_PROFILE_TRANSPORT = $Transport
  if ($env:MINGW_BIN) { $env:PATH = "$env:MINGW_BIN;$env:PATH" }
  $exe = (Resolve-Path -LiteralPath $IndicatorExe).Path
  $out = Join-Path $dir 'stdout.log'; $err = Join-Path $dir 'stderr.log'
  $env:SUMI_CANDIDATE_PROFILE_ID = 'wrong-private-identity-0000'
  $rejected = Invoke-CandidateProbe $exe (Join-Path $dir 'reject-stdout.log') (Join-Path $dir 'reject-stderr.log') 5000
  if ($rejected.ExitCode -ne 2) { throw 'Mismatched private identity was accepted' }
  $env:SUMI_CANDIDATE_PROFILE_ID = $id
  $completed = Invoke-CandidateProbe $exe $out $err 30000
  $ownedPid = $completed.PID
  $exitCode = $completed.ExitCode
  $lines = @(Get-Content -LiteralPath $out)
  $samples = @($lines | Where-Object { $_.StartsWith('CANDIDATE_SAMPLE ') } | ForEach-Object { $_.Substring(17) | ConvertFrom-Json })
  $summaryLine = @($lines | Where-Object { $_.StartsWith('CANDIDATE_SUMMARY ') })
  if ($summaryLine.Count -ne 1) { throw 'Missing candidate summary' }
  $summary = $summaryLine[0].Substring(18) | ConvertFrom-Json
  if ($summary.pid -ne $ownedPid -or $samples.Count -ne 45 -or $summary.samples -ne 45) { throw 'Owned PID or fixture count mismatch' }
  if ($summary.semantic_failures -ne 0 -or @($samples | Where-Object { !$_.semantic }).Count) { throw 'Candidate semantic/layout/font contract failed' }
  foreach ($case in @('cold_first_show','warm_index','same_length_content','different_length_content','longest_selected','nine_plus_cap','emoji_content','candidate_after_hide','registration','registration_nested','candidate_after_registration','rapid_coalescing')) {
    if (@($samples | Where-Object { $_.case -eq $case -and $_.after_paint -and $_.frame_us -ge $_.apply_us -and $_.apply_to_layout_us -ge 0 -and $_.layout_to_after_paint_us -ge 0 }).Count -eq 0) { throw "Missing actual GTK layout/after-paint sample: $case" }
  }
  $noop = @($samples | Where-Object case -eq 'exact_noop')[0]
  if ($noop.rows_created -ne 0 -or $noop.measures -ne 0 -or $noop.positions -ne 0 -or $noop.after_paint) { throw 'Exact duplicate caused work' }
  $rapid = @($samples | Where-Object case -eq 'rapid_coalescing')[0]
  if ($Transport -eq 'notify' -and ($rapid.notifications -ne 9 -or $rapid.idle_reads -ne 1 -or $rapid.apply_calls -ne 1)) { throw 'Notification burst did not coalesce into one real mirror apply' }
  if ($Transport -eq 'poll' -and ($rapid.notifications -ne 0 -or $rapid.idle_reads -ne 0 -or $rapid.apply_calls -ne 1)) { throw 'Polling control did not use real mirror poll path' }
  if ($ExpectReconstruction) {
    if ($exitCode -ne 1 -or $summary.reuse_failures -eq 0 -or $summary.rows_created -le 11) { throw 'Reconstruction negative control unexpectedly passed' }
  } else {
    if ($exitCode -ne 0 -or $summary.reuse_failures -ne 0 -or $summary.rows_created -ne 11) { throw 'Bounded persistent row contract failed' }
    if (@($samples | Where-Object case -eq 'warm_index' | Where-Object { $_.rows_created -ne 0 -or $_.text_updates -ne 2 -or $_.style_updates -ne 2 }).Count) { throw 'Selection-only delta exceeded two text/style updates' }
  }
  $result = [ordered]@{ transport=$Transport; negative_control=[bool]$ExpectReconstruction; executable=$exe; executable_sha256=(Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash; powershell_version=$PSVersionTable.PSVersion.ToString(); rejection=$rejected; process=$completed; summary=$summary; samples=$samples }
  $result | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $dir 'result.json') -Encoding UTF8
  Write-Host "PASS candidate-profile samples=$($samples.Count) semantic_failures=$($summary.semantic_failures) reuse_failures=$($summary.reuse_failures) rows=$($summary.rows_created) transport=$Transport negative_control=$ExpectReconstruction"
  Write-Host "ARTIFACT $dir"
} finally {
  if ($proc -and !$proc.HasExited) { Stop-Process -Id $proc.Id -Force; $proc.WaitForExit(5000) | Out-Null }
  if (Test-Path -LiteralPath $reg) { Remove-Item -LiteralPath $reg -Recurse -Force }
  foreach ($name in $names) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
}
