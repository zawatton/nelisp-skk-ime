param([string]$IndicatorExe = (Join-Path $PSScriptRoot '../target/sumi-skk-ui.exe'),
      [string]$LogDirectory = (Join-Path $PSScriptRoot '../target/candidate-pages-verification'),
      [int]$TimeoutMs = 130000)
# Verifies candidate paging with the real resident renderer:
# `sumi-skk-ui.exe --candidate-paging-selftest` feeds 23 synthetic candidates
# through the actual App/candidate window, selects 0,8,9,17,18,last and back,
# then checks row texts, selected styling, page/range indicator, work-area edge
# anchors, constrained work heights, and the owned HWND + selected-row
# allocation after GTK layout.  It needs no live host, engine, pipe or input.
#
# MUST be run on an automation-owned private desktop named nelisp-private-*
# (the executable itself refuses anywhere else, exit code 2) with a private
# Software\NativeIME-Tests\* identity (set here, removed afterwards).
$ErrorActionPreference = 'Stop'
$exe = [IO.Path]::GetFullPath($IndicatorExe)
$oldKey = $env:NATIVEIME_REGISTRY_KEY
$oldLegacyKey = $env:DDSKK_SETTINGS_KEY
$oldPipe = $env:DDSKK_PIPE_NAME
$oldBus = $env:DBUS_SESSION_BUS_ADDRESS
$dirs = @()
$keys = @()
$null = New-Item -ItemType Directory -Force -Path $LogDirectory

# Starts exactly one child, waits with a bound, and kills only that process.
# Returns @{ ExitCode; Lines; Errors }.  Logs are always copied to
# $LogDirectory, also on failure or timeout.
function Invoke-PagingRun([string]$Label, [string[]]$ExeArguments) {
  $runDir = Join-Path $env:TEMP ("sumi-candidate-pages-" + [guid]::NewGuid().ToString('N'))
  New-Item -ItemType Directory -Path $runDir | Out-Null
  $script:dirs += $runDir
  $out = Join-Path $runDir 'stdout.log'
  $err = Join-Path $runDir 'stderr.log'
  $proc = Start-Process -FilePath $exe -ArgumentList $ExeArguments -WindowStyle Hidden -PassThru `
    -RedirectStandardOutput $out -RedirectStandardError $err
  # Prime the process handle before WaitForExit so the exit code is kept; do
  # not Refresh() before reading ExitCode (Windows PowerShell 5 loses it).
  $null = $proc.Handle
  $timedOut = $false
  try {
    if (-not $proc.WaitForExit($TimeoutMs)) {
      $timedOut = $true
      try { $proc.Kill() } catch {}
      $null = $proc.WaitForExit(10000)
    }
    $lines = @(if (Test-Path -LiteralPath $out) { Get-Content -LiteralPath $out } else { @() })
    $errors = @(if (Test-Path -LiteralPath $err) { Get-Content -LiteralPath $err } else { @() })
    $exitCode = $proc.ExitCode
    return @{ ExitCode = $exitCode; Lines = $lines; Errors = $errors; TimedOut = $timedOut }
  } finally {
    if (Test-Path -LiteralPath $out) { Copy-Item -LiteralPath $out -Destination (Join-Path $LogDirectory ($Label + '-stdout.log')) -Force }
    if (Test-Path -LiteralPath $err) { Copy-Item -LiteralPath $err -Destination (Join-Path $LogDirectory ($Label + '-stderr.log')) -Force }
    $proc.Dispose()
  }
}

try {
  # 1. Safety: the production identity must be refused, quickly, with no window.
  Remove-Item Env:\NATIVEIME_REGISTRY_KEY -ErrorAction SilentlyContinue
  Remove-Item Env:\DDSKK_SETTINGS_KEY -ErrorAction SilentlyContinue
  $refuse = Invoke-PagingRun 'refuse-production' @('--candidate-paging-selftest')
  if ($refuse.TimedOut) { throw 'production-identity refusal timed out' }
  if ($null -eq $refuse.ExitCode -or $refuse.ExitCode -eq 0) {
    throw 'candidate paging self-test must refuse the production identity with an observed nonzero exit'
  }
  Write-Host 'PASS candidate-paging-refuses-production-identity'

  # 2. The real run, with a private test identity.  A private desktop must not
  # autolaunch or wait for the user's session bus: this deliberately
  # unsupported transport makes GApplication registration fail immediately.
  # It is set for this verifier only and restored below.
  $id = [guid]::NewGuid().ToString('N')
  $key = "Software\NativeIME-Tests\SU-PAGES-$id"
  $keys += "HKCU:\$key"
  $env:NATIVEIME_REGISTRY_KEY = $key
  $env:DDSKK_PIPE_NAME = "\\.\pipe\sumi-pages-$id"
  $env:DBUS_SESSION_BUS_ADDRESS = 'disabled:'
  $run = Invoke-PagingRun 'candidate-paging-selftest' @('--candidate-paging-selftest')
  $run.Lines | ForEach-Object { Write-Host $_ }
  $run.Errors | ForEach-Object { Write-Host $_ }
  if ($run.TimedOut) { throw "candidate paging self-test timed out after $TimeoutMs ms (logs in $LogDirectory)" }
  if ($null -eq $run.ExitCode) { throw 'candidate paging self-test exit code was not observed' }
  if ($run.ExitCode -eq 2) {
    throw 'candidate paging self-test refused to run: run this verifier on an automation-owned nelisp-private-* desktop'
  }
  if ($run.ExitCode -ne 0) { throw "candidate paging self-test exit code $($run.ExitCode)" }
  if (@($run.Lines | Where-Object { $_ -like 'FAIL *' }).Count -ne 0) { throw 'candidate paging self-test reported FAIL' }
  foreach ($case in @('viewport-helper-geometry', 'work-area', 'initially-hidden', 'forward-pages',
                      'reverse-pages', 'selection-clamp-display-only', 'anchor-top-left',
                      'anchor-top-right', 'anchor-bottom-left', 'anchor-bottom-right',
                      'anchor-outside-work-area', 'constrained-110-forward',
                      'constrained-110-reverse', 'constrained-200-top-and-bottom',
                      'registration-single-line', 'registration-nested-page',
                      'hidden-after-cancel', 'noactivate-observer', 'row-reuse-and-counters')) {
    if (-not ($run.Lines -contains "PASS candidate-paging-$case")) { throw "candidate paging case missing: $case" }
  }
  $summary = @($run.Lines | Where-Object { $_ -match '^PASS candidate-paging-selftest cases=\d+ failures=0$' })
  if ($summary.Count -ne 1) { throw 'candidate paging summary line missing' }
  Write-Host 'verify-candidate-pages: PASS'
} finally {
  foreach ($path in $keys) {
    if (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path -Recurse -Force }
  }
  $env:NATIVEIME_REGISTRY_KEY = $oldKey
  $env:DDSKK_SETTINGS_KEY = $oldLegacyKey
  $env:DDSKK_PIPE_NAME = $oldPipe
  $env:DBUS_SESSION_BUS_ADDRESS = $oldBus
  foreach ($d in $dirs) {
    if (Test-Path -LiteralPath $d) {
      foreach ($name in @('stdout.log', 'stderr.log')) {
        Remove-Item -LiteralPath (Join-Path $d $name) -Force -ErrorAction SilentlyContinue
      }
      Remove-Item -LiteralPath $d -Force -ErrorAction SilentlyContinue
    }
  }
}
