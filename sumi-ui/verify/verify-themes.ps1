param([string]$IndicatorExe = (Join-Path $PSScriptRoot '../target/sumi-skk-ui.exe'),
      [string]$LogDirectory = (Join-Path $PSScriptRoot '../target/theme-verification'))
# Verifies the popup color theme settings (Display tab).
#  1. --theme-self-test: standalone GUI-flow oracle on never-shown windows.
#  2. --settings-theme-window-selftest: the real settings window; drives the
#     Display tab widgets, the real Apply handler, cancel, reopen and reset.
# Both use a private Software\NativeIME-Tests key, never change the OS light/
# dark preference, show no desktop window and remove their own registry key.
$ErrorActionPreference = 'Stop'
$exe = [IO.Path]::GetFullPath($IndicatorExe)
$oldKey = $env:NATIVEIME_REGISTRY_KEY
$oldLegacyKey = $env:DDSKK_SETTINGS_KEY
$oldRules = $env:NELISP_IME_INPUT_RULES
$oldMap = $env:NELISP_IME_KEYMAP_FILE
$oldPipe = $env:DDSKK_PIPE_NAME
$oldBus = $env:DBUS_SESSION_BUS_ADDRESS
$dir = $null
$dirs = @()
$keys = @()
$null = New-Item -ItemType Directory -Force -Path $LogDirectory

function Invoke-ThemeRun([string]$Flag, [string]$Label) {
  $id = [guid]::NewGuid().ToString('N')
  $script:dir = Join-Path $env:TEMP "sumi-theme-$id"
  $key = "Software\NativeIME-Tests\SU-THEME-$id"
  $script:keys += "HKCU:\$key"
  $script:dirs += $script:dir
  New-Item -ItemType Directory -Path $script:dir | Out-Null
  $env:NATIVEIME_REGISTRY_KEY = $key
  Remove-Item Env:\DDSKK_SETTINGS_KEY -ErrorAction SilentlyContinue
  $env:DDSKK_PIPE_NAME = "\\.\pipe\sumi-theme-$id"
  # A private desktop must not autolaunch or wait for the user's session bus.
  # GApplication can run locally when this deliberately unsupported transport
  # makes bus discovery fail immediately; normal application runs are unchanged.
  $env:DBUS_SESSION_BUS_ADDRESS = 'disabled:'
  $env:NELISP_IME_INPUT_RULES = Join-Path $script:dir 'input-rules.conf'
  $env:NELISP_IME_KEYMAP_FILE = Join-Path $script:dir 'keymap.conf'
  [IO.File]::WriteAllText($env:NELISP_IME_INPUT_RULES, "width = zenkaku`nauto-pair = no`n")
  [IO.File]::WriteAllText($env:NELISP_IME_KEYMAP_FILE, "enabled = yes`nlayout = US`n")
  $out = Join-Path $script:dir 'stdout.log'
  $err = Join-Path $script:dir 'stderr.log'
  $proc = Start-Process -FilePath $exe -ArgumentList $Flag -WindowStyle Hidden -PassThru `
    -RedirectStandardOutput $out -RedirectStandardError $err
  $null = $proc.Handle
  try {
    if (-not $proc.WaitForExit(60000)) { $proc.Kill(); throw "$Label timed out" }
    $lines = @(Get-Content -LiteralPath $out)
    $lines | ForEach-Object { Write-Host $_ }
    Get-Content -LiteralPath $err | ForEach-Object { Write-Host $_ }
    if ($null -eq $proc.ExitCode -or $proc.ExitCode -ne 0) { throw "$Label exit code $($proc.ExitCode)" }
    if (@($lines | Where-Object { $_ -like 'FAIL *' }).Count -ne 0) { throw "$Label reported FAIL" }
    return $lines
  } finally {
    if (Test-Path -LiteralPath $out) { Copy-Item -LiteralPath $out -Destination (Join-Path $LogDirectory ($Label+'-stdout.log')) -Force }
    if (Test-Path -LiteralPath $err) { Copy-Item -LiteralPath $err -Destination (Join-Path $LogDirectory ($Label+'-stderr.log')) -Force }
    $proc.Dispose()
  }
}

try {
  # Safety: the executable must refuse the production identity.
  Remove-Item Env:\NATIVEIME_REGISTRY_KEY -ErrorAction SilentlyContinue
  Remove-Item Env:\DDSKK_SETTINGS_KEY -ErrorAction SilentlyContinue
  $refuse = Start-Process -FilePath $exe -ArgumentList '--theme-self-test' -WindowStyle Hidden -PassThru
  $null = $refuse.Handle
  try {
    if (-not $refuse.WaitForExit(60000)) { $refuse.Kill(); throw 'production-key refusal timed out' }
    if ($null -eq $refuse.ExitCode -or $refuse.ExitCode -eq 0) {
      throw 'theme self-test must refuse the production key with an observed nonzero exit'
    }
  } finally { $refuse.Dispose() }
  Write-Host 'PASS theme-self-test-refuses-production-key'

  # Palette: every preset value and key name from the NeLisp theme code must
  # equal the golden table derived from the former mode_theme.h.  No GTK, no
  # registry access.
  $golden = @(Get-Content -LiteralPath (Join-Path $PSScriptRoot 'theme-golden.csv') | Where-Object { $_ -match '^[a-z]' })
  $dumpOut = Join-Path $LogDirectory 'theme-dump.txt'
  $dump = Start-Process -FilePath $exe -ArgumentList '--theme-dump' -WindowStyle Hidden -PassThru `
    -RedirectStandardOutput $dumpOut -RedirectStandardError (Join-Path $LogDirectory 'theme-dump.err')
  $null = $dump.Handle
  if (-not $dump.WaitForExit(60000)) { $dump.Kill(); throw 'theme-dump timed out' }
  $actual = @(Get-Content -LiteralPath $dumpOut | Where-Object { $_ -match '^[a-z]' })
  $diff = @(Compare-Object $golden $actual -SyncWindow 0)
  if ($golden.Count -ne 84 -or $actual.Count -ne 84 -or $diff.Count -ne 0) {
    $diff | Select-Object -First 5 | ForEach-Object { Write-Host "FAIL palette $($_.SideIndicator) $($_.InputObject)" }
    throw "palette differs from golden table (golden=$($golden.Count) actual=$($actual.Count) diff=$($diff.Count))"
  }
  Write-Host 'PASS theme-palette-matches-golden-84'

  # The native TSF popup palette header is generated from the same dump; any
  # drift (hand edit or stale header) fails here.
  $global:LASTEXITCODE = 0
  & (Join-Path $PSScriptRoot 'gen-native-palette.ps1') -DumpFile $dumpOut -Check
  if ($LASTEXITCODE -ne 0) { throw 'windows/src/mode_theme_palette.h drifted from --theme-dump (run sumi-ui/verify/gen-native-palette.ps1)' }

  $lines = Invoke-ThemeRun '--theme-pill-selftest' 'theme-pill-selftest'
  if (-not ($lines -contains 'THEME-PILL-SELFTEST-PASS (0 failures)') -or
      -not ($lines -contains 'PASS theme-pill-follows-theme-appearance-override')) { throw 'theme pill self-test did not pass' }

  $lines = Invoke-ThemeRun '--theme-self-test' 'theme-self-test'
  if (-not ($lines -contains 'THEME-SELFTEST-PASS (0 failures)')) { throw 'theme self-test did not pass' }
  foreach ($check in @('value-name-contract', 'cancel-writes-nothing', 'invalid-selectors-fall-back',
                       'apply-repairs-selectors-only')) {
    if (-not ($lines -contains "PASS theme-$check")) { throw "theme $check missing" }
  }
  foreach ($check in @('apply-writes-only-edited-slots', 'apply-cleans-invalid-slots-only',
                       'apply-preserves-unrelated-and-legacy-values', 'reopen-restores-selection',
                       'apply-after-reset-removes-only-that-variant')) {
    if (-not ($lines -contains "PASS hidden-settings-theme-$check")) { throw "theme $check missing" }
  }

  $lines = Invoke-ThemeRun '--settings-theme-window-selftest' 'settings-theme-window-selftest'
  if (-not ($lines -contains 'PASS hidden-settings-theme-window-flow failures=0')) {
    throw 'real settings window theme flow did not pass'
  }
  Write-Host 'verify-themes: PASS'
} finally {
  foreach ($path in $keys) {
    if (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path -Recurse -Force }
  }
  $env:NATIVEIME_REGISTRY_KEY = $oldKey
  $env:DDSKK_SETTINGS_KEY = $oldLegacyKey
  $env:NELISP_IME_INPUT_RULES = $oldRules
  $env:NELISP_IME_KEYMAP_FILE = $oldMap
  $env:DDSKK_PIPE_NAME = $oldPipe
  $env:DBUS_SESSION_BUS_ADDRESS = $oldBus
  foreach ($d in $dirs) {
    if (Test-Path -LiteralPath $d) {
      foreach ($name in @('input-rules.conf', 'keymap.conf', 'stdout.log', 'stderr.log')) {
        Remove-Item -LiteralPath (Join-Path $d $name) -Force -ErrorAction SilentlyContinue
      }
      Remove-Item -LiteralPath $d -Force -ErrorAction SilentlyContinue
    }
  }
}
