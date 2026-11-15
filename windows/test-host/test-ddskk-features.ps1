<#
.SYNOPSIS
  DDSKK feature scenarios driven through the live-equivalent TSF harness
  (-Engine quail -MethodStagePath). Same parameters and runner as
  test-mode-authority.ps1. Expected results follow stock DDSKK semantics; a
  FAIL is a gap finding. Scenario jisyo: data/behavior-jisyo.utf8.
#>
[CmdletBinding()]
param(
  [Parameter(Mandatory)][ValidateSet('quail','ddskk','lattice','native')][string]$Engine,
  [Parameter(Mandatory)][string]$BuildDirectory,
  [Parameter(Mandatory)][string]$EngineExecutablePath,
  [Parameter(Mandatory)][string]$RepositoryPath,
  [string]$MethodStagePath = '',
  # Engine 'native': the DDSKK scenarios run against this native method DLL
  # (InputMethodBackend=native in the harness private key) with the fixture jisyo.
  [string]$NativeMethodDll = '',
  [string]$LogDirectory = '',
  [string[]]$Only = @(),
  [int]$ColdLoadSleepSec = 12
)

$ErrorActionPreference = 'Stop'
# -File invocations pass one string; accept a comma-separated list too.
$Only = @($Only | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$utf8 = New-Object Text.UTF8Encoding($false)
[Console]::OutputEncoding = $utf8
$OutputEncoding = $utf8
$harness = Join-Path $PSScriptRoot 'run-harness.ps1'
$bin = [IO.Path]::GetFullPath($BuildDirectory)
$repo = [IO.Path]::GetFullPath($RepositoryPath)
if ($Engine -eq 'quail' -and -not $MethodStagePath) { throw 'quail needs -MethodStagePath' }
if ($Engine -eq 'native' -and -not $NativeMethodDll) { throw 'native needs -NativeMethodDll' }
# The native method runs the scenarios written for the DDSKK engine.
$scenarioEngine = if ($Engine -eq 'native') { 'ddskk' } else { $Engine }
$nativeUser = Join-Path ([IO.Path]::GetTempPath()) ('mode-authority-native-' + [guid]::NewGuid().ToString('N').Substring(0, 8) + '.jisyo')
if (-not $LogDirectory) { $LogDirectory = Join-Path $PSScriptRoot '..\..\target\mode-authority-20261111' }
$LogDirectory = [IO.Path]::GetFullPath($LogDirectory)
New-Item -ItemType Directory -Force $LogDirectory | Out-Null

# Regexes stay ASCII-only (\uXXXX): Windows PowerShell 5.1 decodes a BOM-less
# .ps1 as the ANSI code page.
$HA = [string][char]0x306f; $A = [string][char]0x3042; $KA = [string][char]0x304b
$KATA_A = [string][char]0x30a2; $WIDE_A = [string][char]0xff41; $TRI = [string][char]0x25bd
$DOWN_TRI = [string][char]0x25bc
$KATA_KANA = [string][char]0x30ab + [string][char]0x30ca
$KYOU = [string][char]0x304d + [string][char]0x3087 + [string][char]0x3046
$KARI_NA = [string][char]0x4eee + [string][char]0x540d
$KANJI_KANA = [string][char]0x304b + [string][char]0x3093 + [string][char]0x3058

# Personal jisyo seeded for f7: a reading no system dictionary knows.
$purgeJisyo = Join-Path ([IO.Path]::GetTempPath()) ('ddskk-purge-' + [guid]::NewGuid().ToString('N').Substring(0, 8) + '.jisyo')
function Initialize-PurgeJisyo {
  Remove-Item "$purgeJisyo*" -ErrorAction SilentlyContinue
  [IO.File]::WriteAllText($purgeJisyo, (';; okuri-ari entries.' + "`n" + ';; okuri-nasi entries.' + "`n" + [string][char]0x3077 + [string][char]0x3061 + ' /' + [string][char]0x500b + [string][char]0x4eba + '/' + "`n"), (New-Object Text.UTF8Encoding($false)))
}

$scenarios = @(
  @{ Name='f3-abbrev'; Engines=@('ddskk','quail')
     Script='WAIT500 SLASH f i l e SPACE SETTLE30000 ENTER SETTLE30000:END'
     Match='AFTER END BUF=\[\u30d5\u30a1\u30a4\u30eb(?![\s\S]*[\u25bd\u25bc])'; Reject='' },
  @{ Name='f4-prefix-auto'; Engines=@('ddskk','quail')
     Script='WAIT500 C h o u SPERIOD SETTLE30000 ENTER SETTLE30000:END'
     Match='AFTER END BUF=\[\u8d85(?![\s\S]*[\u25bd\u25bc])'; Reject='' },
  @{ Name='f4-prefix-space'; Engines=@('ddskk','quail')
     Script='WAIT500 C h o u SPERIOD SPACE SETTLE30000 ENTER SETTLE30000:END'
     Match='AFTER END BUF=\[\u8d85(?![\s\S]*[\u25bd\u25bc])'; Reject='' },
  @{ Name='f4-suffix'; Engines=@('ddskk','quail')
     Script='WAIT500 SPERIOD t e k i SPACE SETTLE30000 ENTER SETTLE30000:END'
     Match='AFTER END BUF=\[\u7684(?![\s\S]*[\u25bd\u25bc])'; Reject='' },
  @{ Name='f5-tab-complete'; Engines=@('ddskk','quail')
     Script='WAIT500 S a k u TAB SETTLE30000 ENTER SETTLE30000:END'
     Env=@{ DDSKK_INIT_FILE=(Join-Path (Join-Path $PSScriptRoot 'data') 'skk-init-comp.el'); DDSKK_COMP_JISYO=(Join-Path (Join-Path $PSScriptRoot 'data') 'behavior-jisyo.utf8') }
     Match='AFTER END BUF=\[\u3055\u304f\u3089(?!\u3093)'; Reject='' },
  @{ Name='f5-tab-period-next'; Engines=@('ddskk','quail')
     Script='WAIT500 S a k u TAB SETTLE30000 PERIOD SETTLE30000 ENTER SETTLE30000:END'
     Env=@{ DDSKK_INIT_FILE=(Join-Path (Join-Path $PSScriptRoot 'data') 'skk-init-comp.el'); DDSKK_COMP_JISYO=(Join-Path (Join-Path $PSScriptRoot 'data') 'behavior-jisyo.utf8') }
     Match='AFTER END BUF=\[\u3055\u304f\u3089\u3093\u307c'; Reject='' },
  @{ Name='f5-tab-comma-prev'; Engines=@('ddskk','quail')
     Script='WAIT500 S a k u TAB SETTLE30000 PERIOD SETTLE30000 COMMA SETTLE30000 ENTER SETTLE30000:END'
     Env=@{ DDSKK_INIT_FILE=(Join-Path (Join-Path $PSScriptRoot 'data') 'skk-init-comp.el'); DDSKK_COMP_JISYO=(Join-Path (Join-Path $PSScriptRoot 'data') 'behavior-jisyo.utf8') }
     Match='AFTER END BUF=\[\u3055\u304f\u3089(?!\u3093)'; Reject='' },
  @{ Name='f6-q-start'; Engines=@('ddskk','quail')
     Script='WAIT500 Q k a n a SPACE SETTLE30000 ENTER SETTLE30000:END'
     Match='AFTER END BUF=\[\u4eee\u540d'; Reject='' },
  # Stock X: delete the candidate from the PERSONAL jisyo only, erase the
  # text and end henkan (the y-or-n prompt is skipped; there is no minibuffer).
  # The seeded personal entry exists in no system dictionary.
  @{ Name='f7-x-purge'; Engines=@('ddskk','quail')
     Script='WAIT500 P u t i SPACE SETTLE30000 X SETTLE30000:END'
     Env=@{ DDSKK_USER_JISYO=$purgeJisyo }
     Match='AFTER END BUF=\[\]'; Reject='' },
  @{ Name='f7-x-purge-gone'; Engines=@('ddskk','quail')
     Script='WAIT500 P u t i SPACE SETTLE30000 X SETTLE30000 P u t i SPACE SETTLE30000 ENTER SETTLE30000:END'
     Env=@{ DDSKK_USER_JISYO=$purgeJisyo }
     Match='AFTER END'; Reject='AFTER END BUF=\[.*個人' },
  @{ Name='f8-list-select'; Engines=@('ddskk','quail')
     Script='WAIT500 K a n a SPACE SPACE SPACE SPACE SPACE SETTLE30000 s SETTLE30000:END'
     Match='AFTER END BUF=\[\u9999\u5948'; Reject='' },
  @{ Name='f8-list-select-a'; Engines=@('ddskk','quail')
     Script='WAIT500 K a n a SPACE SPACE SPACE SPACE SPACE SETTLE30000 a SETTLE30000:END'
     Match='AFTER END BUF=\[\u4f73\u5948'; Reject='' },
  @{ Name='f8-x-back'; Engines=@('ddskk','quail')
     Script='WAIT500 K a n a SPACE SETTLE30000 SPACE SETTLE30000 x SETTLE30000 ENTER SETTLE30000:END'
     Match='AFTER END BUF=\[\u4eee\u540d'; Reject='AFTER END BUF=\[\u54c9' },
  @{ Name='f9-lisp'; Engines=@('ddskk','quail')
     Script='WAIT500 SLASH l i s p t e s t SPACE SETTLE30000 ENTER SETTLE30000:END'
     Match='AFTER END BUF=\[abcd'; Reject='' },
  @{ Name='f10-annotation'; Engines=@('ddskk','quail')
     Script='WAIT500 C h u u s h a k u SPACE SETTLE30000 ENTER SETTLE30000:END'
     Match='AFTER END BUF=\[\u6ce8\u91c8'; Reject='AFTER END BUF=\[.*note' },
  @{ Name='f11-ctrlq-reading'; Engines=@('ddskk','quail')
     Script='WAIT500 K a n a CTRLQ SETTLE30000:END'
     Match='AFTER END BUF=\[\uff76\uff85'; Reject='' },
  @{ Name='f11-ctrlq-mode'; Engines=@('ddskk','quail')
     Script='WAIT500 CTRLQ a SETTLE30000:END'
     Match='AFTER END BUF=\[\uff71'; Reject='' },
  @{ Name='f12-backslash-code'; Engines=@('ddskk','quail')
     Script='WAIT500 BACKSLASH SETTLE30000 2 4 2 2 SETTLE30000 ENTER SETTLE30000:END'
     Match='AFTER END BUF=\[\u3042\]'; Reject='' },
  @{ Name='f13-okuri-sokuon'; Engines=@('ddskk','quail')
     Script='WAIT500 K a T t a SETTLE30000 ENTER SETTLE30000:END'
     Match='AFTER END BUF=\[\u52dd\u3063\u305f'; Reject='' },
  @{ Name='u1-egg-like-newline'; Engines=@('ddskk','quail')
     Script='WAIT500 K a n a SPACE SETTLE30000 ENTER SETTLE30000:END'
     Match='AFTER END BUF=\[\u4eee\u540d\]'; Reject='' },
  @{ Name='u2-delete-implies-kakutei-nil'; Engines=@('ddskk','quail')
     Script='WAIT500 K a n a SPACE SETTLE30000 SPACE SETTLE30000 BS SETTLE30000 ENTER SETTLE30000:END'
     Env=@{ DDSKK_INIT_FILE=(Join-Path (Join-Path $PSScriptRoot 'data') 'skk-init-test.el') }
     Match='AFTER END BUF=\[\u4eee\u540d'; Reject='AFTER END BUF=\[\u54c9' },
  @{ Name='u3-auto-insert-paren'; Engines=@('ddskk','quail')
     Script='WAIT500 LBRACKET SETTLE30000:END'
     Match='AFTER END BUF=\[\u300c\u300d\] SEL=1,1'; Reject='' }
)

function Invoke-Scenario($scenario) {
  $ErrorActionPreference = 'Continue'
  $env:DDSKK_HARNESS_DLL_PATH = Join-Path $bin 'ddskk-ime.dll'
  $env:NELISP_IME_ENGINE = if ($Engine -eq 'lattice') { 'lattice' } elseif ($Engine -eq 'native') { 'quail' } else { '' }
  if ($Engine -eq 'native') {
    Remove-Item $nativeUser -ErrorAction SilentlyContinue
    $env:NATIVEIME_SKK_JISYO = [IO.Path]::GetFullPath((Join-Path (Join-Path $PSScriptRoot 'data') 'behavior-jisyo.utf8'))
    $env:NATIVEIME_SKK_USER_JISYO = $nativeUser
  }
  # Under the Quail transport the default repository serves the generic Quail
  # adapter (q, l and L are plain letters and Shift is dropped). METHODSTAGE
  # relaunches the provider from the staged package, which serves the DDSKK
  # method through its native adapter, as the live install does. The new
  # provider needs a cold start (several seconds) before keys are typed.
  $script = if ($Engine -eq 'quail') { 'METHODSTAGE WAIT20000 ' + $scenario.Script } else { $scenario.Script }
  $arguments = @('-NoProfile','-ExecutionPolicy','Bypass','-File',$harness,
    '-Script',$script,
    '-EngineHostPath',(Join-Path $bin 'ddskk-engine-host.exe'),
    '-EngineExecutablePath',$EngineExecutablePath,
    '-RepositoryPath',$repo,
    '-TsfHostExe',(Join-Path $bin 'tsf-host.exe'),
    '-CoreDllPath',(Join-Path $bin 'ddskk-ime-core.dll'),
    '-ColdLoadSleepSec',$ColdLoadSleepSec,'-DebugLog')
  if ($Engine -eq 'quail') { $arguments += @('-InputMethod','ddskk','-MethodStagePath',$MethodStagePath) }
  if ($Engine -eq 'native') { $arguments += @('-NativeMethodModule',[IO.Path]::GetFullPath($NativeMethodDll)) }
  if ($scenario.Env -and $scenario.Env.ContainsKey('DDSKK_USER_JISYO')) { Initialize-PurgeJisyo }
  $envNames = @(if ($scenario.Env) { $scenario.Env.Keys })
  foreach ($name in $envNames) { Set-Item -Path "Env:$name" -Value $scenario.Env[$name] }
  try { $lines = @(& powershell @arguments 2>&1 | ForEach-Object { "$_" }) }
  finally { foreach ($name in @($envNames | Where-Object { $_ })) { Remove-Item -Path "Env:$name" -ErrorAction SilentlyContinue } }
  $log = Join-Path $LogDirectory ("ddskk-features-{0}-{1}.log" -f $Engine, $scenario.Name)
  [IO.File]::WriteAllLines($log, $lines, $utf8)
  return @{ Lines=$lines; Log=$log; Exit=$LASTEXITCODE }
}

$failed = 0
foreach ($scenario in $scenarios) {
  if ($scenario.Engines -notcontains $scenarioEngine) { continue }
  if ($Only.Count -and $Only -notcontains $scenario.Name) { continue }
  if ($scenario.Skip) { Write-Host ("SKIP {0}/{1}: {2}" -f $Engine, $scenario.Name, $scenario.Skip); continue }
  $result = Invoke-Scenario $scenario
  $text = $result.Lines -join "`n"
  $final = ($result.Lines | Where-Object { $_ -match '^AFTER END ' } | Select-Object -Last 1)
  $ok = $result.Exit -eq 0 -and $text -match $scenario.Match -and
        (-not $scenario.Reject -or $text -notmatch $scenario.Reject)
  if ($ok) { Write-Host ("PASS {0}/{1}  {2}" -f $Engine, $scenario.Name, $final) }
  else {
    $failed++
    Write-Host ("FAIL {0}/{1}  exit={2} final=[{3}] log={4}" -f $Engine, $scenario.Name, $result.Exit, $final, $result.Log)
  }
}
Remove-Item $nativeUser -ErrorAction SilentlyContinue
if ($failed) { Write-Host "RESULT FAIL ($failed scenario(s))"; exit 1 }
Write-Host 'RESULT PASS'
exit 0
