[CmdletBinding()]
param(
  [string]$RepositoryPath = "",
  [int]$ColdLoadSleepSec = 12,
  [string]$DllPath = "",
  [string]$TsfHostExe = "",
  [string]$EngineHostPath = "",
  [string]$EngineExecutablePath = ""
)

$ErrorActionPreference = 'Stop'
$utf8 = New-Object Text.UTF8Encoding($false)
[Console]::InputEncoding = $utf8
[Console]::OutputEncoding = $utf8
$OutputEncoding = $utf8
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
if ($RepositoryPath) { $root = [IO.Path]::GetFullPath($RepositoryPath) }
$harness = Join-Path $PSScriptRoot 'run-harness.ps1'
$fixture = Join-Path $PSScriptRoot 'data\behavior-jisyo.utf8'
$hostExe = Join-Path $root 'windows\build\Release\ddskk-engine-host.exe'
if ($EngineHostPath) { $hostExe = $EngineHostPath }
if ([string]::IsNullOrWhiteSpace($DllPath)) {
  $DllPath = Join-Path $root 'windows\build\Release\ddskk-ime.dll'
}

# All old waits guarded engine completion, including WAIT1700 after SPACE.
# SETTLE labels retain the existing assertions verbatim; no real-time delay
# is needed for in-session learning once the commit request has completed.
$script = @(
  # One-character conversion and okuri-ari conversion.
  'K a SPACE SETTLE30000:WAIT1700 ENTER SETTLE30000:WAIT500'
  # Old: K i e R u SPACE -> conversion; new: K i e R u -> conversion.
  # Stock oracle: test-okuri-input.el disappear = candidate, text suffix
  # 25bc6d883048308b ("▼消える"). SPACE would now select the next candidate.
  'K i e R u SETTLE30000:WAIT1700 ENTER SETTLE30000:WAIT500'
  # Stock Q confirms hiragana and starts another preedit; confirm that empty
  # preedit, then independently assert lowercase q's katakana commit.
  'K a n a Q SETTLE30000:WAIT3000 ENTER SETTLE30000:WAIT500 K a n a q SETTLE30000:WAIT5000'
  # Candidate 5, learning, then local two-step Ctrl+G.
  'K a n a SPACE SETTLE30000:WAIT1700 SPACE SETTLE30000 SPACE SETTLE30000 SPACE SETTLE30000 SPACE SETTLE30000 ENTER SETTLE30000:WAIT500'
  'K a n a SPACE SETTLE30000:WAIT1700 CTRLG CTRLG SETTLE30000'
  # Digits/symbols plus application-owned navigation and Ctrl shortcuts.
  'CTX2 0 1 2 3 4 5 6 7 8 9 S1 S2 S3 S4 S5 S6 S7 S8 S9'
  'LEFT RIGHT CTRLC CTRLZ CTRLW CTRLS CTRLA CTX1'
  # Missing candidate -> registration; confirm exactly once.
  'P a p a p a SPACE SETTLE30000:WAIT1700 t e s u t o ENTER SETTLE30000:WAIT500'
  # Cancel registration back to its reading, then dismiss the reading before
  # starting the next episode (DDSKK's ordinary two-step Ctrl+G semantics).
  'P a p a p i SPACE SETTLE30000:WAIT1700 t e CTRLG CTRLG SETTLE30000:WAIT500 k a ENTER SETTLE30000:WAIT500'
  # Direct katakana, wide Latin, F7/F6 and direct Latin modes.
  'q k a q L a S1 SPACE CTRLJ K a n a F7 F6 CTRLG l a CTRLJ'
) -join ' '

$savedDll = $env:DDSKK_HARNESS_DLL_PATH
$savedDictionaries = $env:DDSKK_DICTIONARY_FILES
$savedHost = $env:DDSKK_SKKSERV_HOST
$savedPort = $env:DDSKK_SKKSERV_PORT
$savedEnabled = $env:DDSKK_SKKSERV_ENABLE
try {
  $env:DDSKK_HARNESS_DLL_PATH = [IO.Path]::GetFullPath($DllPath)
  $env:DDSKK_DICTIONARY_FILES = [IO.Path]::GetFullPath($fixture)
  $env:DDSKK_SKKSERV_HOST = '127.0.0.1'
  $env:DDSKK_SKKSERV_PORT = '9'
  $env:DDSKK_SKKSERV_ENABLE = '0'
  $lines = @(& powershell -ExecutionPolicy Bypass -File $harness `
      -Script $script -EngineHostPath $hostExe -RepositoryPath $root `
      -TsfHostExe $TsfHostExe -EngineExecutablePath $EngineExecutablePath `
      -ColdLoadSleepSec $ColdLoadSleepSec 2>&1)
  if ($LASTEXITCODE -ne 0) {
    $lines | ForEach-Object { Write-Host $_ }
    throw "run-harness failed with exit code $LASTEXITCODE"
  }
} finally {
  if ($null -eq $savedDll) { Remove-Item Env:DDSKK_HARNESS_DLL_PATH -ErrorAction SilentlyContinue } else { $env:DDSKK_HARNESS_DLL_PATH = $savedDll }
  if ($null -eq $savedDictionaries) { Remove-Item Env:DDSKK_DICTIONARY_FILES -ErrorAction SilentlyContinue } else { $env:DDSKK_DICTIONARY_FILES = $savedDictionaries }
  if ($null -eq $savedHost) { Remove-Item Env:DDSKK_SKKSERV_HOST -ErrorAction SilentlyContinue } else { $env:DDSKK_SKKSERV_HOST = $savedHost }
  if ($null -eq $savedPort) { Remove-Item Env:DDSKK_SKKSERV_PORT -ErrorAction SilentlyContinue } else { $env:DDSKK_SKKSERV_PORT = $savedPort }
  if ($null -eq $savedEnabled) { Remove-Item Env:DDSKK_SKKSERV_ENABLE -ErrorAction SilentlyContinue } else { $env:DDSKK_SKKSERV_ENABLE = $savedEnabled }
}

$script:behaviorText = $lines -join "`n"
function Require([string]$pattern, [string]$label) {
  if ($script:behaviorText -notmatch $pattern) {
    $lines | ForEach-Object { Write-Host $_ }
    throw "DDSKK behavior failed: $label"
  }
}

# Keep regex literals ASCII-only: Windows PowerShell 5.1 decodes a BOM-less
# UTF-8 .ps1 as the active ANSI codepage. .NET regex expands \uXXXX itself.
Require 'AFTER WAIT500 BUF=\[\u868a\].*COMP=-' 'one-character conversion'
Require 'AFTER WAIT500 BUF=\[\u868a\u6d88\u3048\u308b\].*COMP=-' 'okuri-ari conversion'
# Q may be applied before the harness samples the buffer (synchronous
# provider reply) or after it; only the settled state is the contract.
Require '(?s)AFTER Q BUF=\[\u868a\u6d88\u3048\u308b(\u25bd\u304b\u306a|\u304b\u306a\u25bd)\].*?AFTER WAIT3000 BUF=\[\u868a\u6d88\u3048\u308b\u304b\u306a\u25bd\] SEL=7,7 COMP=4,7' 'Shift+Q hiragana commit and fresh preedit'
Require 'AFTER WAIT5000 BUF=\[\u868a\u6d88\u3048\u308b\u304b\u306a\u30ab\u30ca\].*COMP=-' 'lowercase q katakana commit'
Require 'AFTER WAIT500 BUF=\[\u868a\u6d88\u3048\u308b\u304b\u306a\u30ab\u30ca\u4f73\u5948\].*COMP=-' 'candidate traversal beyond four'
Require 'AFTER WAIT1700 BUF=\[\u868a\u6d88\u3048\u308b\u304b\u306a\u30ab\u30ca\u4f73\u5948\u25bc\u4f73\u5948\]' 'committed candidate learning'
Require 'AFTER CTRLG BUF=\[\u868a\u6d88\u3048\u308b\u304b\u306a\u30ab\u30ca\u4f73\u5948\u25bd\u304b\u306a\]' 'candidate cancellation restores reading'

foreach ($token in @('0','1','2','3','4','5','6','7','8','9',
                      'S1','S2','S3','S4','S5','S6','S7','S8','S9')) {
  Require ("KEYLAT token={0} .*claimed=1" -f $token) "claimed literal $token"
}
foreach ($token in @('LEFT','RIGHT','CTRLC','CTRLZ','CTRLW','CTRLS','CTRLA')) {
  Require ("KEYLAT token={0} .*claimed=0" -f $token) "application-owned $token"
}
Require 'AFTER WAIT500 BUF=\[[^\]]*\u3066\u3059\u3068\].*COMP=-' 'registration confirm'
if ($script:behaviorText -match '\u3066\u3059\u3068\u3066\u3059\u3068') { throw 'DDSKK behavior failed: registration duplicated text' }
Require '(?s)AFTER CTRLG BUF=\[[^\r\n]*\u25bd\u3071\u3071\u3074\].*?AFTER WAIT500 BUF=\[[^\r\n]*\u3066\u3059\u3068\].*COMP=-' 'registration Ctrl+G cancellation'
Require 'AFTER ENTER BUF=\[[^\]]*\u3066\u3059\u3068\u304b\].*COMP=-' 'cancelled registration cannot leak later'
Require 'AFTER a BUF=\[[^\]]*\u3066\u3059\u3068\u304b\u30ab\].*COMP=-' 'direct katakana mode'
Require 'AFTER CTRLJ BUF=\[[^\]]*\uff41\uff01\u3000\].*COMP=-' 'wide Latin mode'
Require 'AFTER F7 BUF=\[[^\]]*\u25bd\u30ab\u30ca\]' 'F7 katakana transliteration'
Require 'AFTER F6 BUF=\[[^\]]*\u25bd\u304b\u306a\]' 'F6 hiragana transliteration'
Require 'KEYLAT token=a .*claimed=0' 'direct Latin pass-through'

$ctrlG = @($lines | Where-Object { $_ -match '^KEYLAT token=CTRLG .*total_us=(\d+) ' } |
  ForEach-Object { if ($_ -match 'total_us=(\d+)') { [int]$Matches[1] } })
if ($ctrlG.Count -ne 5 -or ($ctrlG | Measure-Object -Maximum).Maximum -gt 20000) {
  throw "DDSKK behavior failed: Ctrl+G exceeded 20 ms ($($ctrlG -join ',') us)"
}

# The third sample cancels registration while its queued typing worker can
# own EngineClient's transaction mutex. TestKeyDown must claim it locally.
$registrationCancel = @($lines | Where-Object { $_ -match '^KEYLAT token=CTRLG ' })[2]
if ($registrationCancel -notmatch 'test_us=(\d+)' -or [int]$Matches[1] -gt 20000) {
  throw "DDSKK behavior failed: registration cancel claim waited for engine ($registrationCancel)"
}

[pscustomobject]@{
  Result = 'PASS'
  CtrlGMaxMs = [Math]::Round((($ctrlG | Measure-Object -Maximum).Maximum / 1000.0), 3)
  Assertions = 46
}
