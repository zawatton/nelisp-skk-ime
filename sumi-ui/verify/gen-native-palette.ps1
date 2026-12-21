# Generates windows/src/mode_theme_palette.h from `sumi-skk-ui.exe --theme-dump`.
# The single palette source is sumi-ui/indicator/theme-logic.el; the native TSF
# popup must never carry a hand-written copy.  Dump rows:
#   theme,appearance,mode,component,0xBBGGRR,value-name
# Usage:
#   gen-native-palette.ps1 -IndicatorExe <exe>            # rewrite the header
#   gen-native-palette.ps1 -DumpFile <dump.txt> -Check    # exit 1 on drift
param([string]$IndicatorExe = (Join-Path $PSScriptRoot '../target/sumi-skk-ui.exe'),
      [string]$DumpFile = '',
      [string]$Header = (Join-Path $PSScriptRoot '../../windows/src/mode_theme_palette.h'),
      [switch]$Check)
$ErrorActionPreference = 'Stop'
$themes = @('ddskk', 'corvus')
$appearances = @('light', 'dark')
$modes = @('hiragana', 'katakana', 'jisx0201', 'latin', 'wide-latin', 'abbrev', 'closed')
$components = @('text', 'background', 'border')

if (-not $DumpFile) {
  $exe = [IO.Path]::GetFullPath($IndicatorExe)
  $tmp = Join-Path ([IO.Path]::GetTempPath()) ("gen-palette-" + [guid]::NewGuid().ToString('N') + '.txt')
  try {
    $proc = Start-Process -FilePath $exe -ArgumentList '--theme-dump' -WindowStyle Hidden -PassThru -RedirectStandardOutput $tmp
    $null = $proc.Handle
    if (-not $proc.WaitForExit(60000)) { $proc.Kill(); throw 'theme-dump timed out' }
    if ($proc.ExitCode -ne 0) { throw "theme-dump exit code $($proc.ExitCode)" }
    $lines = @(Get-Content -LiteralPath $tmp)
  } finally { Remove-Item -LiteralPath $tmp -Force -ErrorAction SilentlyContinue }
} else {
  $lines = @(Get-Content -LiteralPath $DumpFile)
}

$table = @{}
foreach ($line in ($lines | Where-Object { $_ -match '^[a-z]' })) {
  $f = $line.Split(',')
  if ($f.Count -ne 6 -or $f[4] -notmatch '^0x[0-9A-Fa-f]{1,6}$') { throw "bad dump row: $line" }
  $table["$($f[0]),$($f[1]),$($f[2]),$($f[3])"] = [Convert]::ToUInt32($f[4].Substring(2), 16)
}
if ($table.Count -ne 84) { throw "expected 84 distinct dump rows, got $($table.Count)" }

$sb = New-Object System.Text.StringBuilder
function Add([string]$s) { [void]$sb.Append($s).Append("`n") }
Add '/* GENERATED - do not edit.'
Add ' * Source of truth: sumi-ui/indicator/theme-logic.el (NeLisp).'
Add ' * Generator:       sumi-ui/verify/gen-native-palette.ps1 (from `sumi-skk-ui.exe --theme-dump`).'
Add ' * Drift check:     gen-native-palette.ps1 -Check, run by sumi-ui/verify/verify-themes.ps1.'
Add ' *'
Add ' * Values are COLORREF 0x00BBGGRR.  Index: [theme][dark][mode][component]'
Add ' * theme: 0 ddskk, 1 corvus; dark: 0 light, 1 dark; mode: hiragana, katakana,'
Add ' * jisx0201, latin, wide-latin, abbrev, closed; component: text, background, border. */'
Add '#ifndef NATIVEIME_MODE_THEME_PALETTE_H'
Add '#define NATIVEIME_MODE_THEME_PALETTE_H'
Add ''
Add '#include <stdint.h>'
Add ''
Add 'static const uint32_t kSkkModeThemePalette[2][2][7][3] = {'
foreach ($t in $themes) {
  Add '  {'
  foreach ($a in $appearances) {
    Add "    { /* $t $a */"
    foreach ($m in $modes) {
      $v = foreach ($c in $components) {
        $key = "$t,$a,$m,$c"
        if (-not $table.ContainsKey($key)) { throw "missing dump row $key" }
        '0x{0:X8}u' -f $table[$key]
      }
      Add ("      {{{0}}}, /* {1} */" -f ($v -join ', '), $m)
    }
    Add '    },'
  }
  Add '  },'
}
Add '};'
Add ''
Add '#endif /* NATIVEIME_MODE_THEME_PALETTE_H */'
$text = $sb.ToString()

$headerPath = [IO.Path]::GetFullPath($Header)
if ($Check) {
  $current = if (Test-Path -LiteralPath $headerPath) { [IO.File]::ReadAllText($headerPath) } else { '' }
  if ($current -ne $text) {
    Write-Host "FAIL native-palette-header-drift: $headerPath differs from the --theme-dump palette; run gen-native-palette.ps1"
    exit 1
  }
  Write-Host 'PASS native-palette-header-matches-theme-dump'
  exit 0
}
[IO.File]::WriteAllText($headerPath, $text, (New-Object System.Text.UTF8Encoding($false)))
Write-Host "wrote $headerPath"
