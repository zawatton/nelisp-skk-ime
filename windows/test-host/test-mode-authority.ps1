<#
.SYNOPSIS
  Engine-as-input-mode-authority scenarios for one engine (quail, ddskk or
  lattice), driven through the private TSF harness. Exit code is non-zero on
  any failed assertion.

.DESCRIPTION
  Every scenario starts a fresh private engine host (run-harness.ps1), types a
  key script and asserts the document text. The scenarios check that the core
  and the provider never disagree about the input mode:

    ctrlj-after-latin   kana, l, Latin typing, Ctrl+J, then "h a" gives a kana
    provider-sees-mode  l, a, Ctrl+J, then Shift-started "K a" starts a reading
    katakana-wide       (ddskk, quail) q and L are visible to the provider and
                        a following normal key agrees with the mode
    reopen-latin        close and reopen the keyboard in Latin: still Latin
    reopen-katakana     same for katakana
    reopen-composing    close with a reading open (the provider resets), reopen:
                        the last provider-reported mode is requested again

  The inline MODE request scenario is the Emacs-driven open-mode case of
  test-inline-preedit.py (ddskk only); see -InlineCase.

  Scenarios an engine cannot express are skipped with the reason printed.

.EXAMPLE
  powershell -File windows\test-host\test-mode-authority.ps1 -Engine quail `
    -BuildDirectory build\lane-b\Release -EngineExecutablePath $Runtime `
    -RepositoryPath target\mode-authority-20261111\repo -MethodStagePath $Package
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

# name, key script, regex that must match, regex that must NOT match, engines
$scenarios = @(
  @{ Name='ctrlj-after-latin'; Engines=@('quail','ddskk')
     Script='WAIT500 l x y z CTRLJ h a SETTLE30000:END'
     Match="AFTER END BUF=\[[^\]]*$HA\]"; Reject='AFTER END BUF=\[[^\]]*ha\]' },
  @{ Name='ctrlj-after-latin'; Engines=@('lattice')
     Skip='Lattice has no Latin state: l is a plain romaji key, so there is no Latin to leave' },
  @{ Name='provider-sees-mode'; Engines=@('ddskk','quail')
     Script='WAIT500 l a CTRLJ K a SETTLE30000:END'
     Match="AFTER END BUF=\[[^\]]*$TRI$KA\]"; Reject='' },
  @{ Name='provider-sees-mode'; Engines=@('lattice')
     Script='WAIT500 CTRLJ k a CTRLJ SETTLE30000:END'
     Match="AFTER END BUF=\[[^\]]*$KA\]"; Reject='' },
  @{ Name='katakana-wide'; Engines=@('ddskk','quail')
     Script='WAIT500 q a q a L a CTRLJ a SETTLE30000:END'
     Match="AFTER END BUF=\[[^\]]*$KATA_A$A$WIDE_A$A\]"; Reject='' },
  @{ Name='katakana-wide'; Engines=@('lattice')
     Skip='Lattice provider has a single kana state: q and L are not mode keys' },
  # Pre: the mode is proven before close. READY drains the mode key's
  # acknowledgement before the probe a. Latin: tsf-host inserts no app text for
  # an unclaimed key, so the proof is the KEYLAT token=a claimed=0 event between
  # READY and MODE plus an empty document. Kana retains the probe character:
  # close must preserve committed text and discard only the pending reading.
  @{ Name='reopen-latin'; Engines=@('ddskk','quail')
     Script='WAIT500 l SETTLE30000:READY a SETTLE30000:MODE IMEOFF WAIT500 IMEON WAIT500 a SETTLE30000:END'
     Pre=@(@{ Label='READY'; Buf=''; Comp='-' }, @{ Label='MODE'; Buf=''; Comp='-'; Key='a'; Claimed=0 })
     Match='AFTER END BUF=\[\]'; Reject="AFTER END BUF=\[[^\]]*$A" },
  @{ Name='reopen-latin'; Engines=@('lattice')
     Skip='Lattice has no Latin state' },
  @{ Name='reopen-katakana'; Engines=@('ddskk','quail')
     Script='WAIT500 q SETTLE30000:READY a SETTLE30000:MODE IMEOFF WAIT500 IMEON WAIT500 a SETTLE30000:END'
     Pre=@(@{ Label='READY'; Buf=''; Comp='-' }, @{ Label='MODE'; Buf=$KATA_A; Comp='-' })
     Match="(?m)^AFTER END BUF=\[$KATA_A$KATA_A\] SEL=2,2 COMP=-\r?$"; Reject='' },
  @{ Name='reopen-katakana'; Engines=@('lattice')
     Script='WAIT500 IMEOFF WAIT500 IMEON WAIT500 k a CTRLJ SETTLE30000:END'
     Match="AFTER END BUF=\[[^\]]*$KA\]"; Reject='' },
  # Backspace over the marker must leave the marker state (DDSKK
  # skk-delete-backward-char); otherwise the next Shift-started key is lost.
  @{ Name='bs-over-marker'; Engines=@('ddskk','quail')
     Script='WAIT500 K a WAIT300 BS WAIT200 BS WAIT300 K a SETTLE30000:END'
     Match="AFTER END BUF=\[$TRI$KA\]"; Reject='' },
  # No settle between K a and IMEOFF: the reading is still pending at close.
  @{ Name='reopen-composing'; Engines=@('ddskk','quail')
     Script='WAIT500 q SETTLE30000:READY a SETTLE30000:MODE K a IMEOFF WAIT500 IMEON WAIT500 a SETTLE30000:END'
     Pre=@(@{ Label='READY'; Buf=''; Comp='-' }, @{ Label='MODE'; Buf=$KATA_A; Comp='-' })
     Match="(?m)^AFTER END BUF=\[$KATA_A$KATA_A\] SEL=2,2 COMP=-\r?$"; Reject='' }
)

# Shift-skew regression (direct OnKeyDown, no OnTestKeyDown, like Emacs). The
# thread keyboard state is skewed against the physical Shift state through the
# DDSKK_HARNESS_SHIFT_SKEW test seam: thread-lacks drops a Shift that is down,
# thread-stale keeps a Shift that is not down. Each shift scenario must give
# the same document under both skews.
foreach ($skew in 'thread-lacks','thread-stale') {
  $skewEnv = @{ DDSKK_HARNESS_DIRECT_KEYDOWN='1'; DDSKK_HARNESS_SHIFT_SKEW=$skew }
  $scenarios += @(
    # Shift+1 in the ▼ candidate state commits the candidate and inserts '!'.
    @{ Name="shift-digit-in-conversion-$skew"; Engines=@('ddskk','quail'); Env=$skewEnv
       Script='WAIT500 K a n a SPACE SETTLE30000:WAIT1700 S1 SETTLE30000:END'
       Match='AFTER END BUF=\[[^\]]+!\]'; Reject="AFTER END BUF=\[[^\]]*$DOWN_TRI" },
    # A plain q after the reading is the katakana key, never Shift+Q.
    @{ Name="kana-q-$skew"; Engines=@('ddskk','quail'); Env=$skewEnv
       Script='WAIT500 K a n a q SETTLE30000:END'
       Match="AFTER END BUF=\[$KATA_KANA\]"; Reject='' },
    # Shift+1 in plain hiragana input (no reading) inserts '!' after the kana.
    @{ Name="hira-shift-digit-$skew"; Engines=@('ddskk','quail'); Env=$skewEnv
       Script='WAIT500 k a S1 SETTLE30000:END'
       Match="AFTER END BUF=\[$([char]0x304b)[!$([char]0xff01)]\]"; Reject='' },
    # Shift+1 while a reading is open must not be lost.
    @{ Name="reading-shift-digit-$skew"; Engines=@('ddskk','quail'); Env=$skewEnv
       Script='WAIT500 K a S1 SETTLE30000:END'
       Match="AFTER END BUF=\[[^\]]*[!$([char]0xff01)][^\]]*\]"; Reject='' },
    # Shift+K starts the reading and keeps the k.
    @{ Name="shift-k-you-$skew"; Engines=@('ddskk','quail'); Env=$skewEnv
       Script='WAIT500 K y o u SETTLE30000:END'
       Match="AFTER END BUF=\[$TRI$KYOU\]"; Reject='' }
  )
}

# Word registration: converting a word inside the registration prompt and
# confirming it with ENTER inserts it exactly once (no replay on the next key).
$regInner = @{ Script='WAIT500 P a p a p a SPACE SETTLE30000:WAIT1700 K a n a SPACE SETTLE30000 ENTER SETTLE30000 K a n j i SPACE SETTLE30000 ENTER SETTLE30000 ENTER SETTLE30000:END'
               Match="AFTER END BUF=\[$KARI_NA$KANJI_KANA\]"; Reject="$KARI_NA$KARI_NA" }
# Shift+symbol keys must insert their character in hiragana mode: plain, inside
# a triangle reading (DDSKK converts the reading first), and after a
# conversion (triangle-down) was started.
# Layout-neutral symbols only (? ! $ | _ :); Shift+2 differs between layouts.
$symPlain = @{ Script='WAIT500 k a SSLASH S1 S4 SBACKSLASH SMINUS SSEMICOLON SETTLE30000:END'
  Match="AFTER END BUF=\[$KA\?!\`$\|_:\]"; Reject='' }
$symReading = @{ Script='WAIT500 K a S1 S4 SBACKSLASH SMINUS SETTLE30000:END'
  Match="AFTER END BUF=\[[^\]]*!\`$\|_\]"; Reject='' }
$symConverted = @{ Script='WAIT500 K a SPACE SETTLE30000 SBACKSLASH SETTLE30000 SMINUS SETTLE30000:END'
  Match="AFTER END BUF=\[[^\]]*\|_\]"; Reject="AFTER END BUF=\[[^\]]*$DOWN_TRI" }
$symDirect = @{ DDSKK_HARNESS_DIRECT_KEYDOWN='1'; DDSKK_HARNESS_SHIFT_SKEW='thread-lacks' }
$scenarios += @(
  (@{ Name='shift-symbols-plain'; Engines=@('ddskk','quail'); Env=@{} } + $symPlain),
  (@{ Name='shift-symbols-plain-direct'; Engines=@('ddskk','quail'); Env=$symDirect } + $symPlain),
  (@{ Name='shift-symbols-reading'; Engines=@('ddskk','quail'); Env=@{} } + $symReading),
  (@{ Name='shift-symbols-reading-direct'; Engines=@('ddskk','quail'); Env=$symDirect } + $symReading),
  (@{ Name='shift-symbols-converted'; Engines=@('ddskk','quail'); Env=@{} } + $symConverted),
  (@{ Name='shift-symbols-converted-direct'; Engines=@('ddskk','quail'); Env=$symDirect } + $symConverted)
)
$scenarios += @(
  (@{ Name='registration-inner-commit'; Engines=@('ddskk','quail') } + $regInner),
  (@{ Name='registration-inner-commit-direct'; Engines=@('ddskk','quail')
     Env=@{ DDSKK_HARNESS_DIRECT_KEYDOWN='1'; DDSKK_HARNESS_SHIFT_SKEW='thread-lacks' } } + $regInner)
)

# DDSKK features bound to rules/readings must keep working in kana mode.
# '@' runs skk-today (inserts today's date, so the document gains the year
# character) instead of inserting a literal '@' (Shift+2 on a US keyboard).
# Numeric conversion: Q 1 2 3 e n SPACE converts "123en" through the "#en"
# entry of data/behavior-jisyo.utf8 (#3 = kanji numerals) and ENTER commits it.
$NEN = [string][char]0x5e74; $HYAKU = [string][char]0x767e; $NI = [string][char]0x4e8c
$JU = [string][char]0x5341; $SAN = [string][char]0x4e09
$scenarios += @(
  @{ Name='at-sign-today'; Engines=@('ddskk','quail')
     Script='WAIT500 S2 SETTLE30000:END'
     Match="AFTER END BUF=\[[^\]]*$NEN"; Reject='AFTER END BUF=\[@' },
  @{ Name='numeric-conversion'; Engines=@('ddskk','quail')
     Script='WAIT500 Q 1 2 3 e n SETTLE30000 SPACE SETTLE30000 ENTER SETTLE30000:END'
     Match="AFTER END BUF=\[$HYAKU$NI$JU$SAN"; Reject="AFTER END BUF=\[[^\]]*[$TRI$DOWN_TRI]" }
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
  $envNames = @(if ($null -ne $scenario.Env) { $scenario.Env.Keys })
  foreach ($name in $envNames) { Set-Item -Path "Env:$name" -Value $scenario.Env[$name] }
  try { $lines = @(& powershell @arguments 2>&1 | ForEach-Object { "$_" }) }
  finally { foreach ($name in $envNames) { Remove-Item -Path "Env:$name" -ErrorAction SilentlyContinue } }
  $log = Join-Path $LogDirectory ("mode-authority-{0}-{1}.log" -f $Engine, $scenario.Name)
  [IO.File]::WriteAllLines($log, $lines, $utf8)
  return @{ Lines=$lines; Log=$log; Exit=$LASTEXITCODE }
}

# Last AFTER <label> line of one run: @{ Index; Buf; Comp } or $null.
function Get-After($lines, [string]$label) {
  $pattern = '^AFTER ' + [regex]::Escape($label) + ' BUF=\[(.*)\] SEL=\d+,\d+ COMP=(\S+)\s*$'
  for ($i = $lines.Count - 1; $i -ge 0; $i--) {
    $m = [regex]::Match($lines[$i], $pattern)
    if ($m.Success) { return @{ Index = $i; Buf = $m.Groups[1].Value; Comp = $m.Groups[2].Value } }
  }
  return $null
}
# An entry may also carry Key/Claimed: a KEYLAT token=<Key> ... claimed=<Claimed>
# line must lie strictly between the previous snapshot and this one.
function Test-Pre($lines, $pre) {
  if (-not $pre) { return @() }
  $problems = @(); $prev = -1
  foreach ($p in $pre) {
    $a = Get-After $lines $p.Label
    if (-not $a) { $problems += "missing AFTER $($p.Label)"; continue }
    if ($a.Buf -cne $p.Buf -or $a.Comp -cne $p.Comp) { $problems += "$($p.Label) buf=[$($a.Buf)] comp=$($a.Comp)" }
    if ($a.Index -le $prev) { $problems += "$($p.Label) out of order" }
    if ($p.Key) {
      $pattern = '^KEYLAT token=' + [regex]::Escape($p.Key) + ' .*claimed=' + [int]$p.Claimed + ' '
      $seen = $false
      for ($i = $prev + 1; $i -lt $a.Index; $i++) { if ($lines[$i] -match $pattern) { $seen = $true; break } }
      if (-not $seen) { $problems += "$($p.Label) missing KEYLAT token=$($p.Key) claimed=$($p.Claimed)" }
    }
    $prev = $a.Index
  }
  $end = Get-After $lines 'END'
  if ($end -and $prev -ge $end.Index) { $problems += 'precondition after END' }
  return $problems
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
  $preProblems = @(if ($scenario.Pre) { Test-Pre $result.Lines $scenario.Pre })
  if ($preProblems.Count) { $ok = $false; Write-Host ("PRECONDITION {0}/{1}: {2}" -f $Engine, $scenario.Name, ($preProblems -join '; ')) }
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
