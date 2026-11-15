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
  # Declares a deliberately delayed provider fixture; it does not create delay.
  # Pending-Space assertions require this profile because a fast provider may
  # already be in Latin mode when Space arrives. Default runs stay ordinary.
  [switch]$DelayedProviderChecks,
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

# U1 matchers. The claim lines are anchored to a whole log line: the normal
# path prints "KEYDOWN vk=0D eaten=1" (only after TestKeyDown claimed the key),
# the direct path prints "DIRECT KEYDOWN vk=0D eaten=1". The final-text pattern
# needs the literal text immediately followed by "]", so an embedded CR/LF
# (which would split the BUF=[...] line) cannot match.
$u1Init = Join-Path (Join-Path $PSScriptRoot 'data') 'skk-init-test.el'
$u1Env = @{ DDSKK_INIT_FILE=$u1Init }
$u1EnvDirect = @{ DDSKK_INIT_FILE=$u1Init; DDSKK_HARNESS_DIRECT_KEYDOWN='1'; DDSKK_HARNESS_SHIFT_SKEW='thread-lacks' }
$u1Positive = '(?ms)\A(?=.*^(?:DIRECT )?KEYDOWN vk=0D eaten=1\r?$)(?=.*^AFTER END BUF=\[\u4eee\u540d\])'

# Registration Ctrl+G cancel: enter registration for a reading absent from the
# fixture (same reading as registration-inner-commit), type the distinctive
# inner word a i u, CTRLG, ENTER. With DDSKK_HARNESS_DIAGNOSTICS=1 the TSF
# layer prints "KEYBRANCH vk=.. branch=.. state=.." per key. While the
# registration editor owns input a key's final branch is registration-queue /
# registration-async-key / registration-async-control / registration-retry
# (plain "registration" survives only for Ctrl+J), so those are matched, in
# order: inner printable key (a=41 i=49 u=55) -> Ctrl+G (vk=47) -> Enter
# after cancellation takes the normal return/Quail path -> literal reading
# (pa pa pa, hiragana) and does not contain the inner word.
$regCancelKeys = 'KEYBRANCH vk=(?:41|49|55) branch=registration-(?:queue|async-key|retry) state='
$regCancelG = 'KEYBRANCH vk=47 branch=registration-(?:queue|async-control|retry) state='
$regCancelReturn = 'KEYBRANCH vk=0D branch=(?:return|quail-provider) state='
$regCancelText = 'AFTER END BUF=\[\u3071\u3071\u3071\]'
$regCancel = @{ Script='WAIT500 P a p a p a SPACE SETTLE30000:REG a i u SETTLE30000 CTRLG SETTLE30000 ENTER SETTLE30000:END'
                Match=('(?s)' + $regCancelKeys + '.*?' + $regCancelG + '.*?' + $regCancelReturn + '.*?' + $regCancelText)
                Reject='AFTER END BUF=\[[^\]]*\u3042\u3044\u3046' }

$scenarios = @(
  @{ Name='f3-abbrev'; Engines=@('ddskk','quail')
     Script='WAIT500 SLASH f i l e SPACE SETTLE30000 ENTER SETTLE30000:END'
     Match='AFTER END BUF=\[\u30d5\u30a1\u30a4\u30eb(?![\s\S]*[\u25bd\u25bc])'; Reject='' },
  @{ Name='f4-prefix-auto'; Engines=@('ddskk','quail')
     Script='WAIT500 C h o u SPERIOD SETTLE30000 ENTER SETTLE30000:END'
     Match='AFTER END BUF=\[\u8d85(?![\s\S]*[\u25bd\u25bc])'; Reject='' },
  @{ Name='f4-prefix-space'; Engines=@('ddskk','quail')
     Script='WAIT500 C h o u SPERIOD SPACE SETTLE30000 CTRLG SETTLE30000 ENTER SETTLE30000:END'
     Match='AFTER END BUF=\[\u8d85(?![\s\S]*[\u25bd\u25bc])'; Reject='' },
  @{ Name='f4-suffix'; Engines=@('ddskk','quail')
     Script='WAIT500 Q SPERIOD t e k i SPACE SETTLE30000 ENTER SETTLE30000:END'
     Match='AFTER END BUF=\[\u7684(?![\s\S]*[\u25bd\u25bc])'; Reject='' },
  @{ Name='f4-suffix-after-candidate'; Engines=@('ddskk','quail')
     Script='WAIT500 K a n a SPACE SETTLE30000 SPERIOD t e k i SPACE SETTLE30000 ENTER SETTLE30000:END'
     Match='AFTER END BUF=\[\u4eee\u540d\u7684(?![\s\S]*[\u25bd\u25bc])'; Reject='' },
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
     Script='WAIT500 P u t i SPACE SETTLE30000:CAND X SETTLE30000:END'
     Env=@{ DDSKK_HARNESS_SEED_JISYO=$purgeJisyo }
     Match='(?s)AFTER CAND BUF=\[[^\]\r\n]*\u500b\u4eba.*AFTER END BUF=\[\]'; Reject='' },
  @{ Name='f7-x-purge-gone'; Engines=@('ddskk','quail')
     Script='WAIT500 P u t i SPACE SETTLE30000:CAND X SETTLE30000 P u t i SPACE SETTLE30000:POST ENTER SETTLE30000:END'
     Env=@{ DDSKK_HARNESS_SEED_JISYO=$purgeJisyo }
     Match='(?s)AFTER CAND BUF=\[[^\]\r\n]*\u500b\u4eba.*AFTER END'; Reject='AFTER (POST|END) BUF=\[[^\]\r\n]*\u500b\u4eba' },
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
  # U1: skk-egg-like-newline=t (skk-init-test.el) => Enter confirming a
  # candidate is claimed (KEYDOWN eaten=1) and no CR/LF reaches the app, so the
  # document is exactly the committed text. Only t is verified here; nil is not
  # (the core always commits without forwarding Enter while composing).
  @{ Name='u1-egg-like-newline'; Engines=@('ddskk','quail')
     Script='WAIT500 K a n a SPACE SETTLE30000 ENTER SETTLE30000:END'
     Env=$u1Env
     Match=$u1Positive; Reject='' },
  @{ Name='u1-egg-like-newline-direct'; Engines=@('ddskk','quail')
     Script='WAIT500 K a n a SPACE SETTLE30000 ENTER SETTLE30000:END'
     Env=$u1EnvDirect
     Match=$u1Positive; Reject='' },
  # Negative control: idle Enter (no composition) is not claimed and leaves an
  # empty document. The positive u1 assertion applied to this log must FAIL,
  # hence Reject=$u1Positive.
  @{ Name='u1-idle-enter-control'; Engines=@('ddskk','quail')
     Script='WAIT500 ENTER SETTLE30000:END'
     Env=$u1Env
     Match='(?ms)\A(?=.*^TESTKEYDOWN vk=0D eaten=0 \(key not claimed\))(?=.*^AFTER END BUF=\[\])'
     Reject=$u1Positive },
  @{ Name='u2-delete-implies-kakutei-nil'; Engines=@('ddskk','quail')
     Script='WAIT500 K a n a SPACE SETTLE30000 SPACE SETTLE30000 BS SETTLE30000 ENTER SETTLE30000:END'
     Env=@{ DDSKK_INIT_FILE=(Join-Path (Join-Path $PSScriptRoot 'data') 'skk-init-test.el') }
     Match='AFTER END BUF=\[\u4eee\u540d'; Reject='AFTER END BUF=\[\u54c9' },
  @{ Name='u3-auto-insert-paren'; Engines=@('ddskk','quail')
     Script='WAIT500 LBRACKET SETTLE30000:END'
     Match='AFTER END BUF=\[\u300c\u300d\] SEL=1,1'; Reject='' }
)
$scenarios += @(
  (@{ Name='registration-cancel-ctrlg'; Engines=@('ddskk','quail')
     Env=@{ DDSKK_HARNESS_DIAGNOSTICS='1' } } + $regCancel),
  (@{ Name='registration-cancel-ctrlg-direct'; Engines=@('ddskk','quail')
     Env=@{ DDSKK_HARNESS_DIAGNOSTICS='1'; DDSKK_HARNESS_DIRECT_KEYDOWN='1'; DDSKK_HARNESS_SHIFT_SKEW='thread-lacks' } } + $regCancel)
)

# F12 end-to-end code input (bare BACKSLASH, VK_OEM_5, opens the raw code field).
# Several invocations share one launch (a cold start costs ~32 s). A code is
# never a dictionary registration, so diagnostics are on and any
# "REGISTRATION_LEARNING queued=1" line (the native word-registration learning
# path; queued=0 is allowed) or the "code input" prompt (an overlay string, not
# app text) reaching the document fails the case. Expected scalars come from
# Python iso2022_jp_2004, not from the resolver: JIS 2422 = kuten 4-2 = U+3042;
# plane 2 2-1-1 = U+20089 (surrogates d840 dc89); U+1F600 = d83d de00;
# plane 1 1-1-2 = U+3001 and 1-1-8 = U+FF1B (list cells 2 and 8 of row 1).
# '+' is typed as SEQUALS (shifted VK_OEM_PLUS) and '-' as MINUS.
$codeEnv = @{ DDSKK_HARNESS_DIAGNOSTICS='1' }
$codeReject = '(?m)^REGISTRATION_LEARNING queued=1(?:\s|$)|AFTER END BUF=\[[^\]]*\u30b3\u30fc\u30c9\u5165\u529b'
$scenarios += @(
  @{ Name='f12-code-formats'; Engines=@('ddskk','quail'); Env=$codeEnv
     Script=('WAIT500 BACKSLASH SETTLE30000 2 4 2 2 SETTLE30000 ENTER SETTLE30000 ' +
             'BACKSLASH SETTLE30000 4 MINUS 2 SETTLE30000 ENTER SETTLE30000 ' +
             'BACKSLASH SETTLE30000 2 MINUS 1 MINUS 1 SETTLE30000 ENTER SETTLE30000 ' +
             'BACKSLASH SETTLE30000 u SEQUALS 1 f 6 0 0 SETTLE30000 ENTER SETTLE30000:END')
     Match='AFTER END BUF=\[\u3042\u3042\ud840\udc89\ud83d\ude00\]'; Reject=$codeReject },
  # Empty Enter -> list; s = cell 2 (U+3001); Space = next page, a = cell 8
  # (U+FF1B); Space then BS returns to page 1, s = cell 2 again.
  @{ Name='f12-code-menu'; Engines=@('ddskk','quail'); Env=$codeEnv
     Script=('WAIT500 BACKSLASH SETTLE30000 ENTER SETTLE30000 s SETTLE30000 ' +
             'BACKSLASH SETTLE30000 ENTER SETTLE30000 SPACE SETTLE30000 a SETTLE30000 ' +
             'BACKSLASH SETTLE30000 ENTER SETTLE30000 SPACE SETTLE30000 BS SETTLE30000 s SETTLE30000:END')
     Match='AFTER END BUF=\[\u3001\uff1b\u3001\]'; Reject=$codeReject },
  # U+D800 is a surrogate: Enter must keep the field open, six BS erase
  # "u+d800", then U+3042 commits only the hiragana (no lone surrogate).
  @{ Name='f12-code-invalid-retry'; Engines=@('ddskk','quail'); Env=$codeEnv
     Script='WAIT500 BACKSLASH SETTLE30000 u SEQUALS d 8 0 0 SETTLE30000 ENTER SETTLE30000 BS BS BS BS BS BS SETTLE30000 u SEQUALS 3 0 4 2 SETTLE30000 ENTER SETTLE30000:END'
     Match='AFTER END BUF=\[\u3042\]'; Reject=$codeReject },
  # Pending reading, open code, type an unconfirmed valid code (U+30A2),
  # Ctrl+G restores the exact checkpoint; Enter commits the unchanged reading.
  @{ Name='f12-code-cancel-direct'; Engines=@('ddskk','quail')
     Env=@{ DDSKK_HARNESS_DIAGNOSTICS='1'; DDSKK_HARNESS_DIRECT_KEYDOWN='1'; DDSKK_HARNESS_SHIFT_SKEW='thread-lacks' }
     Script='WAIT500 K a n a SETTLE30000 BACKSLASH SETTLE30000 u SEQUALS 3 0 a 2 SETTLE30000 CTRLG SETTLE30000 ENTER SETTLE30000:END'
     Match='AFTER END BUF=\[\u304b\u306a\]'
     Reject=($codeReject + '|AFTER END BUF=\[[^\]]*(?:\u30a2|u\+30a2)') }
)

# Pending-Space key ownership (run with a worker delay, e.g. B100, so work is
# still pending when the key arrives; nothing here waits to hide that case).
# Claims are read from the KEYLAT line of each token (claimed=<0|1>).
# idle-control: Ctrl+J alone is not pending printable input, so the following
# bare Space must stay unclaimed (SPACE claimed=0) while Ctrl+J itself is
# claimed. The final buffer is not asserted: the host does not generally
# emulate unclaimed app events. No composition may remain.
# latin-replay: K a n a leaves a reading, the queued l commits it and requests
# Latin, and the Space typed behind it is claimed up front and must survive
# replay after the mode becomes Latin: exact U+304B U+306A then ASCII Space.
$scenarios += @(
  @{ Name='pending-space-idle-control'; Engines=@('quail'); Profile='delayed'
     Script='WAIT500 CTRLJ SPACE SETTLE30000:END'
     Match=('(?ms)\A(?=.*^KEYLAT token=CTRLJ [^\r\n]*claimed=1 direct=[01]\r?$)' +
            '(?=.*^KEYLAT token=SPACE [^\r\n]*claimed=0 direct=[01]\r?$)' +
            '(?=.*^AFTER END BUF=\[[^\r\n]*\] SEL=\d+,\d+ COMP=-\r?$)')
     Reject='' },
  @{ Name='pending-space-latin-replay'; Engines=@('quail'); Profile='delayed'
     Script='WAIT500 K a n a l SPACE SETTLE30000:END'
     Match=('(?ms)\A(?=.*^KEYLAT token=SPACE [^\r\n]*claimed=1 direct=[01]\r?$)' +
            '(?=.*^AFTER END BUF=\[\u304b\u306a\x20\] SEL=\d+,\d+ COMP=-\r?$)')
     Reject='' }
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
  if ($scenario.Env -and $scenario.Env.ContainsKey('DDSKK_HARNESS_SEED_JISYO')) { Initialize-PurgeJisyo }
  $envNames = @(if ($scenario.Env) { $scenario.Env.Keys })
  foreach ($name in $envNames) { Set-Item -Path "Env:$name" -Value $scenario.Env[$name] }
  try { $lines = @(& powershell @arguments 2>&1 | ForEach-Object { "$_" }) }
  finally { foreach ($name in @($envNames | Where-Object { $_ })) { Remove-Item -Path "Env:$name" -ErrorAction SilentlyContinue } }
  $log = Join-Path $LogDirectory ("ddskk-features-{0}-{1}.log" -f $Engine, $scenario.Name)
  [IO.File]::WriteAllLines($log, $lines, $utf8)
  return @{ Lines=$lines; Log=$log; Exit=$LASTEXITCODE }
}

function Select-FeatureScenarios($Available, [string[]]$Only, [bool]$Delayed) {
  $Available = @($Available)
  $Only = @($Only)
  $unknown = @($Only | Where-Object { $_ -notin @($Available.Name) })
  if ($unknown.Count) { throw ("Unknown or unavailable scenarios: " + ($unknown -join ', ')) }
  if ($Only.Count) {
    $profileBlocked = @($Available | Where-Object { $_.Profile -eq 'delayed' -and $Only -contains $_.Name })
    if ($profileBlocked.Count -and -not $Delayed) {
      throw ("Profile error: delayed-core scenarios require -DelayedProviderChecks: " + (($profileBlocked | ForEach-Object { $_.Name }) -join ', '))
    }
    return @($Available | Where-Object { $Only -contains $_.Name })
  }
  if ($Delayed) { return @($Available | Where-Object { $_.Profile -eq 'delayed' }) }
  return @($Available | Where-Object { $_.Profile -ne 'delayed' })
}

$available = @($scenarios | Where-Object { $_.Engines -contains $scenarioEngine })
try { $selected = @(Select-FeatureScenarios $available $Only ([bool]$DelayedProviderChecks)) }
catch { Write-Host 'RESULT checked=0 findings=1 skipped=0'; throw }
if (-not $selected.Count) {
  Write-Host 'RESULT checked=0 findings=1 skipped=0'
  throw "No scenarios selected for $Engine"
}
$failed = 0
$checkedScenarios = 0
$skippedScenarios = 0
foreach ($scenario in $selected) {
  if ($scenario.Skip) { $skippedScenarios++; Write-Host ("SKIP {0}/{1}: {2}" -f $Engine, $scenario.Name, $scenario.Skip); continue }
  $checkedScenarios++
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
if (-not $checkedScenarios) { $failed++ }
Write-Host ("RESULT checked={0} findings={1} skipped={2}" -f $checkedScenarios, $failed, $skippedScenarios)
if ($failed) { Write-Host "RESULT FAIL ($failed scenario(s))"; exit 1 }
Write-Host 'RESULT PASS'
exit 0
