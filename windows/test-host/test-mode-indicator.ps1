<#
.SYNOPSIS
  Native same-mode indicator checks: a same-mode Ctrl+J must re-show the owned
  mode-indicator popup, which then hides again, and ordinary same-mode typing
  must not re-show it. Exit code is non-zero on any failed check.

.DESCRIPTION
  Two quail scenarios, each in a fresh private run-harness:

    normal  OnTestKeyDown -> OnKeyDown (the well-behaved host call order)
    direct  DDSKK_HARNESS_DIRECT_KEYDOWN=1: OnKeyDown only (Emacs-like hosts)

  Key script (after METHODSTAGE WAIT20000):
    WAIT500 CTRLJ SETTLE30000:PRIME WAIT3500 MODEUI:BEFORE
    CTRLJ SETTLE30000:REQUESTED MODEUI:REFLASH
    WAIT3500 MODEUI:HIDDEN a SETTLE30000:TYPED MODEUI:TYPING SETTLE30000:END

  MODEUI:<label> is the tsf-host observation of the in-process popup window
  (class DdskkModeIndicatorWindow, PID-filtered EnumWindows/IsWindowVisible):
    MODEUI label=<ascii> visible=<0|1> matches=<n>

  Required: PRIME and REQUESTED snapshots exactly empty with no composition
  (same-mode Ctrl+J inserts no text); BEFORE visible=0; REFLASH visible=1 with
  at least one matched window; HIDDEN and TYPING visible=0; TYPED and END
  exactly one Hiragana A (U+3042) with no composition; every observation and
  snapshot present exactly once and in script order; the key log shows the
  scenario's own path (direct=1 for every key and a DIRECT KEYDOWN line per key
  in 'direct', direct=0 and no DIRECT KEYDOWN line in 'normal'). A missing
  precondition, observation or a native failure is a failure; an unknown or
  empty -Only selection fails.

.EXAMPLE
  powershell -File windows\test-host\test-mode-indicator.ps1 -Engine quail `
    -BuildDirectory build\lane-b\Release -EngineExecutablePath $Runtime `
    -RepositoryPath target\mode-indicator\repo -MethodStagePath $Package
#>
[CmdletBinding()]
param(
  [Parameter(Mandatory)][ValidateSet('quail')][string]$Engine,
  [Parameter(Mandatory)][string]$BuildDirectory,
  [Parameter(Mandatory)][string]$EngineExecutablePath,
  [Parameter(Mandatory)][string]$RepositoryPath,
  [Parameter(Mandatory)][string]$MethodStagePath,
  [string]$LogDirectory = '',
  [string[]]$Only = @(),
  [int]$ColdLoadSleepSec = 12
)

$ErrorActionPreference = 'Stop'
$utf8 = New-Object Text.UTF8Encoding($false)
[Console]::OutputEncoding = $utf8
$OutputEncoding = $utf8
$harness = Join-Path $PSScriptRoot 'run-harness.ps1'
$bin = [IO.Path]::GetFullPath($BuildDirectory)
$repo = [IO.Path]::GetFullPath($RepositoryPath)
if (-not $LogDirectory) { $LogDirectory = Join-Path $PSScriptRoot '..\..\target\mode-indicator-20261115' }
$LogDirectory = [IO.Path]::GetFullPath($LogDirectory)

# Regexes stay ASCII-only: Windows PowerShell 5.1 decodes a BOM-less .ps1 as
# the ANSI code page, so the Hiragana letter is built from its code point.

function Add-Check($r, [bool]$ok, [string]$message) {
  $r.Checked++
  if (-not $ok) { [void]$r.Problems.Add($message) }
}

# Every line matching $pattern as @{ Index; M }, in log order.
function Get-LineMatches($lines, [string]$pattern) {
  $found = New-Object Collections.ArrayList
  for ($i = 0; $i -lt $lines.Count; $i++) {
    $m = [regex]::Match([string]$lines[$i], $pattern)
    if ($m.Success) { [void]$found.Add(@{ Index = $i; M = $m }) }
  }
  return $found.ToArray()
}

# Evaluate one run's raw lines. Returns @{ Checked; Problems }.
function Test-IndicatorLog($lines, $exitCode, [bool]$direct) {
  $hiraganaA = [string][char]0x3042
  $r = @{ Checked = 0; Problems = (New-Object Collections.ArrayList) }
  $lines = @($lines)
  Add-Check $r ($exitCode -eq 0) "harness exit=$exitCode"
  $fatal = @($lines | Where-Object { $_ -match '^SETTLE FAIL' -or $_ -match '^HR KeyDown=' -or $_ -match '^HARNESS_ENGINE_OFFLINE' })
  Add-Check $r ($fatal.Count -eq 0) ("fatal marker: " + ($fatal -join ' | '))

  # Document snapshots: AFTER <label> BUF=[..] SEL=a,b COMP=<span-or-dash>.
  $pos = @{}
  foreach ($label in 'PRIME', 'REQUESTED', 'TYPED', 'END') {
    $pattern = '^AFTER ' + $label + ' BUF=\[(.*)\] SEL=\d+,\d+ COMP=(\S+)\s*$'
    $found = @(Get-LineMatches $lines $pattern)
    $countOk = if ($label -eq 'END') { $found.Count -ge 1 } else { $found.Count -eq 1 }
    Add-Check $r $countOk "AFTER $label count=$($found.Count)"
    if ($found.Count -ge 1) {
      $pick = $found[$found.Count - 1]
      $buf = $pick.M.Groups[1].Value
      $comp = $pick.M.Groups[2].Value
      $want = if ($label -eq 'TYPED' -or $label -eq 'END') { $hiraganaA } else { '' }
      Add-Check $r (($buf -ceq $want) -and ($comp -ceq '-')) "AFTER $label buf=[$buf] comp=$comp (want buf=[$want] comp=-)"
      $pos[$label] = $pick.Index
    }
  }

  # Popup observations: MODEUI label=<ascii> visible=<0|1> matches=<n>.
  $modePattern = '^\s*MODEUI label=(\S+) visible=([01]) matches=(\d+)\s*$'
  $modeAll = @(Get-LineMatches $lines $modePattern)
  $modeRaw = @($lines | Where-Object { $_ -match '^\s*MODEUI' })
  Add-Check $r (($modeRaw.Count -eq 4) -and ($modeAll.Count -eq 4)) "MODEUI lines=$($modeRaw.Count) well-formed=$($modeAll.Count) (want 4)"
  $expected = @(
    @{ Label = 'BEFORE';  Visible = '0'; MinMatches = 0 },
    @{ Label = 'REFLASH'; Visible = '1'; MinMatches = 1 },
    @{ Label = 'HIDDEN';  Visible = '0'; MinMatches = 0 },
    @{ Label = 'TYPING';  Visible = '0'; MinMatches = 0 }
  )
  foreach ($e in $expected) {
    $one = @($modeAll | Where-Object { $_.M.Groups[1].Value -ceq $e.Label })
    Add-Check $r ($one.Count -eq 1) "MODEUI $($e.Label) count=$($one.Count)"
    if ($one.Count -eq 1) {
      $visible = $one[0].M.Groups[2].Value
      $matchCount = [int]$one[0].M.Groups[3].Value
      Add-Check $r (($visible -ceq $e.Visible) -and ($matchCount -ge $e.MinMatches)) "MODEUI $($e.Label) visible=$visible matches=$matchCount (want visible=$($e.Visible) matches>=$($e.MinMatches))"
      $pos[$e.Label] = $one[0].Index
    }
  }

  # Script order across snapshots and observations.
  $order = 'PRIME', 'BEFORE', 'REQUESTED', 'REFLASH', 'HIDDEN', 'TYPED', 'TYPING', 'END'
  $complete = $true
  foreach ($label in $order) { if (-not $pos.ContainsKey($label)) { $complete = $false } }
  $ordered = $complete
  if ($complete) {
    for ($i = 1; $i -lt $order.Count; $i++) { if ($pos[$order[$i]] -le $pos[$order[$i - 1]]) { $ordered = $false } }
  }
  Add-Check $r $ordered 'observations/snapshots missing or out of script order (PRIME BEFORE REQUESTED REFLASH HIDDEN TYPED TYPING END)'

  # Key path evidence: KEYLAT ... claimed=<0|1> direct=<0|1>.
  $keys = @(Get-LineMatches $lines '^KEYLAT token=(\S+) .*claimed=([01]) direct=([01])\s*$')
  $tokens = (@($keys | ForEach-Object { $_.M.Groups[1].Value }) -join ',')
  Add-Check $r ($tokens -ceq 'CTRLJ,CTRLJ,a') "KEYLAT tokens=[$tokens] (want CTRLJ,CTRLJ,a)"
  $wantFlag = if ($direct) { '1' } else { '0' }
  $wrongPath = @($keys | Where-Object { $_.M.Groups[3].Value -cne $wantFlag })
  Add-Check $r (($keys.Count -gt 0) -and ($wrongPath.Count -eq 0)) "KEYLAT direct flag: $($wrongPath.Count) of $($keys.Count) key(s) not direct=$wantFlag"
  $directLines = @(Get-LineMatches $lines '^DIRECT KEYDOWN vk=[0-9A-Fa-f]{2} eaten=[01]\s*$')
  $wantDirectLines = if ($direct) { 3 } else { 0 }
  Add-Check $r ($directLines.Count -eq $wantDirectLines) "DIRECT KEYDOWN lines=$($directLines.Count) (want $wantDirectLines)"
  if ($keys.Count -eq 3 -and $complete) {
    $keyOrder = ($keys[0].Index -lt $pos['PRIME']) -and
                ($keys[1].Index -gt $pos['BEFORE']) -and ($keys[1].Index -lt $pos['REQUESTED']) -and
                ($keys[2].Index -gt $pos['HIDDEN']) -and ($keys[2].Index -lt $pos['TYPED'])
    Add-Check $r $keyOrder 'key events are not in script order relative to the observations'
  } else {
    Add-Check $r $false 'key order not checkable (need 3 KEYLAT lines and all observations)'
  }
  return $r
}

function Get-ProcessEnv([string]$name) { return [Environment]::GetEnvironmentVariable($name, 'Process') }
function Set-ProcessEnv([string]$name, $value) { [Environment]::SetEnvironmentVariable($name, $value, 'Process') }

function Invoke-Case($case) {
  $ErrorActionPreference = 'Continue'
  # METHODSTAGE relaunches the provider from the staged package (DDSKK native
  # adapter) and needs a cold start before keys are typed.
  $script = 'METHODSTAGE WAIT20000 ' + $case.Script
  $arguments = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $harness,
    '-Script', $script,
    '-EngineHostPath', (Join-Path $bin 'ddskk-engine-host.exe'),
    '-EngineExecutablePath', $EngineExecutablePath,
    '-RepositoryPath', $repo,
    '-TsfHostExe', (Join-Path $bin 'tsf-host.exe'),
    '-CoreDllPath', (Join-Path $bin 'ddskk-ime-core.dll'),
    '-ColdLoadSleepSec', $ColdLoadSleepSec, '-DebugLog',
    '-InputMethod', 'ddskk', '-MethodStagePath', $MethodStagePath)
  $names = @('DDSKK_HARNESS_DIRECT_KEYDOWN', 'DDSKK_HARNESS_SHIFT_SKEW', 'DDSKK_HARNESS_DLL_PATH', 'NELISP_IME_ENGINE')
  $saved = @{}
  foreach ($n in $names) { $saved[$n] = Get-ProcessEnv $n }
  $lines = @(); $exit = $null
  try {
    Set-ProcessEnv 'DDSKK_HARNESS_DLL_PATH' (Join-Path $bin 'ddskk-ime.dll')
    Set-ProcessEnv 'NELISP_IME_ENGINE' $null
    Set-ProcessEnv 'DDSKK_HARNESS_SHIFT_SKEW' $null
    Set-ProcessEnv 'DDSKK_HARNESS_DIRECT_KEYDOWN' $(if ($case.Direct) { '1' } else { $null })
    $lines = @(& powershell @arguments 2>&1 | ForEach-Object { "$_" })
    $exit = $LASTEXITCODE
  }
  finally {
    foreach ($n in $names) { Set-ProcessEnv $n $saved[$n] }
  }
  $log = Join-Path $LogDirectory ("mode-indicator-{0}-{1}.log" -f $Engine, $case.Name)
  [IO.File]::WriteAllLines($log, [string[]]$lines, $utf8)
  return @{ Lines = $lines; Log = $log; Exit = $exit }
}

$sequence = 'WAIT500 CTRLJ SETTLE30000:PRIME WAIT3500 MODEUI:BEFORE ' +
            'CTRLJ SETTLE30000:REQUESTED MODEUI:REFLASH ' +
            'WAIT3500 MODEUI:HIDDEN a SETTLE30000:TYPED MODEUI:TYPING SETTLE30000:END'
$cases = @(
  @{ Name = 'normal'; Direct = $false; Script = $sequence },
  @{ Name = 'direct'; Direct = $true;  Script = $sequence }
)

$checked = 0
$findings = 0
function Stop-Failed([string]$message) {
  Write-Host "FAIL $message"
  Write-Host "RESULT checked=$checked findings=$($findings + 1)"
  Write-Host 'FAIL'
  exit 1
}

if (-not (Test-Path -LiteralPath $harness)) { Stop-Failed "run-harness.ps1 not found next to this script: $harness" }

$selected = $cases
if ($PSBoundParameters.ContainsKey('Only')) {
  $requested = @($Only | ForEach-Object { "$_" -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
  if ($requested.Count -eq 0) { Stop-Failed 'empty -Only selection' }
  $known = @($cases | ForEach-Object { $_.Name })
  $unknown = @($requested | Where-Object { $known -cnotcontains $_ })
  if ($unknown.Count) { Stop-Failed ("unknown -Only name(s): " + ($unknown -join ',') + " (known: " + ($known -join ',') + ")") }
  $selected = @($cases | Where-Object { $requested -ccontains $_.Name })
}
if (@($selected).Count -eq 0) { Stop-Failed 'no scenario selected' }

New-Item -ItemType Directory -Force $LogDirectory | Out-Null

foreach ($case in $selected) {
  $run = Invoke-Case $case
  $result = Test-IndicatorLog $run.Lines $run.Exit ([bool]$case.Direct)
  $checked += $result.Checked
  $findings += $result.Problems.Count
  if ($result.Problems.Count -eq 0) {
    Write-Host ("PASS {0}/{1} checks={2} log={3}" -f $Engine, $case.Name, $result.Checked, $run.Log)
  } else {
    Write-Host ("FAIL {0}/{1} exit={2} problems={3} log={4}" -f $Engine, $case.Name, $run.Exit, $result.Problems.Count, $run.Log)
    foreach ($p in $result.Problems) { Write-Host "  - $p" }
  }
}

Write-Host "RESULT checked=$checked findings=$findings"
if ($checked -gt 0 -and $findings -eq 0) { Write-Host 'PASS'; exit 0 }
Write-Host 'FAIL'
exit 1
