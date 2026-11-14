<#
.SYNOPSIS
  The Elisp-built SKK native method (windows/native-methods/skk-min) through
  the private TSF harness (backend native, engine id quail).

.DESCRIPTION
  Build the DLLs first (NELISP_ROOT = NeLisp checkout with the AOT object layer):
    bash windows/native-methods/skk-min/build.sh OUT\skk-min.dll
    bash windows/native-methods/skk-min/build.sh OUT\skk-min-no-rules.dll no-rules
    (likewise no-euc, no-learn, no-okuri)
  and pass the directory holding them as -DllDirectory.

  Scenarios assert the final document text (AFTER END BUF=[...]).  Every case
  uses a private temp user jisyo (NATIVEIME_SKK_USER_JISYO) that is deleted at
  exit; the user's real jisyo files are never touched.  Negative controls are
  builds with one feature disabled; they must NOT produce the expected text.
  Never touches the live settings key; run-harness.ps1 uses a private one.
#>
[CmdletBinding()]
param(
  [Parameter(Mandatory)][string]$BuildDirectory,
  [Parameter(Mandatory)][string]$EngineExecutablePath,
  [Parameter(Mandatory)][string]$RepositoryPath,
  [Parameter(Mandatory)][string]$DllDirectory,
  [string]$LogDirectory = ''
)
$ErrorActionPreference = 'Stop'
$utf8 = New-Object Text.UTF8Encoding($false)
[Console]::OutputEncoding = $utf8
$harness = Join-Path $PSScriptRoot 'run-harness.ps1'
$bin = [IO.Path]::GetFullPath($BuildDirectory)
$dlls = [IO.Path]::GetFullPath($DllDirectory)
if (-not $LogDirectory) { $LogDirectory = Join-Path $PSScriptRoot '..\..\target\native-skk' }
$LogDirectory = [IO.Path]::GetFullPath($LogDirectory)
New-Item -ItemType Directory -Force $LogDirectory | Out-Null
$jisyo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot 'data\behavior-jisyo.utf8'))
$work = Join-Path ([IO.Path]::GetTempPath()) ("native-skk-" + [guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Force $work | Out-Null

function U([int[]]$cps) { -join ($cps | ForEach-Object { [char]::ConvertFromUtf32($_) }) }
function Dll([string]$variant) {
  $name = if ($variant) { "skk-min-$variant.dll" } else { 'skk-min.dll' }
  return Join-Path $dlls $name
}
function Invoke-Case([string]$name, [string]$module, [string]$keys, [string]$dict, [string]$user, [string]$server = '',
                     [switch]$RegistryConfig, [string[]]$HarnessArgs = @()) {
  $ErrorActionPreference = 'Continue'
  $env:DDSKK_HARNESS_DLL_PATH = Join-Path $bin 'ddskk-ime.dll'
  $env:NELISP_IME_ENGINE = 'quail'
  # RegistryConfig: no dictionary environment variable at all; the method must
  # read the harness private key (DictionaryFiles, SkkServ*) instead.
  Remove-Item Env:DDSKK_DICTIONARY_FILES -ErrorAction SilentlyContinue
  if ($RegistryConfig) { Remove-Item Env:NATIVEIME_SKK_JISYO -ErrorAction SilentlyContinue }
  else { $env:NATIVEIME_SKK_JISYO = $dict }
  $env:NATIVEIME_SKK_USER_JISYO = $user
  if ($server) { $env:NATIVEIME_SKK_SERVER = $server } else { Remove-Item Env:NATIVEIME_SKK_SERVER -ErrorAction SilentlyContinue }
  $arguments = @('-NoProfile','-ExecutionPolicy','Bypass','-File',$harness,
    '-Script',"WAIT500 $keys SETTLE3000:END",
    '-EngineHostPath',(Join-Path $bin 'ddskk-engine-host.exe'),
    '-EngineExecutablePath',$EngineExecutablePath,
    '-RepositoryPath',[IO.Path]::GetFullPath($RepositoryPath),
    '-TsfHostExe',(Join-Path $bin 'tsf-host.exe'),
    '-CoreDllPath',(Join-Path $bin 'ddskk-ime-core.dll'),
    '-NativeMethodModule',$module,'-DebugLog') + $HarnessArgs
  $lines = @(& powershell @arguments 2>&1 | ForEach-Object { "$_" })
  $log = Join-Path $LogDirectory "native-skk-$name.log"
  [IO.File]::WriteAllLines($log, $lines, $utf8)
  $final = ($lines | Where-Object { $_ -match '^AFTER END ' } | Select-Object -Last 1)
  return @{ Final=$final; Exit=$LASTEXITCODE; Log=$log }
}
function Matches($r, [string]$want) {
  return ($r.Exit -eq 0 -and $r.Final -match ('^AFTER END BUF=\[' + [regex]::Escape($want) + '\]'))
}

$failed = 0
function Expect([string]$name, $r, [string]$want) {
  if (Matches $r $want) { Write-Host "PASS native-skk/$name  $($r.Final)" }
  else { $script:failed++; Write-Host "FAIL native-skk/$name exit=$($r.Exit) want=[$want] final=[$($r.Final)] log=$($r.Log)" }
}
function ExpectNot([string]$name, $r, [string]$want) {
  if ($r.Exit -eq 0 -and $r.Final -and -not (Matches $r $want)) { Write-Host "PASS native-skk/$name (detected)  $($r.Final)" }
  else { $script:failed++; Write-Host "FAIL native-skk/$name NOT detected final=[$($r.Final)] log=$($r.Log)" }
}
function NewUser([string]$tag) {
  $path = Join-Path $work "user-$tag.jisyo"
  Remove-Item $path -ErrorAction SilentlyContinue
  return $path
}

try {
  $good = Dll ''
  $ka_na = U 0x304B,0x306A
  $KANA = U 0x4EEE,0x540D          # first candidate of the fixture reading "kana"
  $KANA2 = U 0x54C9                # second candidate
  $cases = @(
    @{ Name='romaji';       Keys='k a n a';                   Want=$ka_na },
    @{ Name='nn-sokuon';    Keys='k k a n n a';               Want=(U 0x3063,0x304B,0x3093,0x3042) },
    @{ Name='convert';      Keys='K a n a SPACE ENTER';       Want=$KANA },
    @{ Name='next-cand';    Keys='K a n a SPACE SPACE ENTER'; Want=$KANA2 },
    @{ Name='katakana-q';   Keys='q k a';                     Want=(U 0x30AB) },
    @{ Name='shift-1';      Keys='S1';                        Want='!' },
    # A printable key while a candidate is shown commits it first (DDSKK
    # implicit kakutei); the next reading must not replace the committed word.
    @{ Name='implicit-commit-upper'; Keys='K a n a SPACE K a n a SPACE ENTER'; Want=($KANA + $KANA) },
    @{ Name='implicit-commit-lower'; Keys='K a n a SPACE k a';     Want=($KANA + (U 0x304B)) },
    # In Latin mode the core passes keys to the application (nothing is typed
    # in the harness); C-j returns to kana and the next key is composed again.
    @{ Name='latin-ctrlj';  Keys='l a CTRLJ a';               Want=(U 0x3042) }
  )
  foreach ($c in $cases) {
    Expect $c.Name (Invoke-Case $c.Name $good $c.Keys $jisyo (NewUser $c.Name)) $c.Want
  }
  $r = Invoke-Case 'negative-no-rules' (Dll 'no-rules') 'k a n a' $jisyo (NewUser 'nr')
  ExpectNot 'negative-no-rules' $r $ka_na

  # Okurigana: "kie" + R + u -> okuri-ari entry, candidate + okurigana.
  $KIERU = U 0x6D88,0x3048,0x308B
  Expect 'okuri' (Invoke-Case 'okuri' $good 'K i e R u ENTER' $jisyo (NewUser 'okuri')) $KIERU
  # Katakana mode (DDSKK): the reading is shown in katakana, looked up in
  # hiragana, the okurigana follows the mode, and q in preedit commits hiragana.
  Expect 'kata-preedit' (Invoke-Case 'kata-preedit' $good 'q K a n a' $jisyo (NewUser 'kp')) ((U 0x25BD) + (U 0x30AB,0x30CA))
  Expect 'kata-convert' (Invoke-Case 'kata-convert' $good 'q K a n a SPACE ENTER' $jisyo (NewUser 'kc')) $KANA
  Expect 'kata-preedit-q' (Invoke-Case 'kata-preedit-q' $good 'q K a n a q' $jisyo (NewUser 'kq')) $ka_na
  Expect 'kata-okuri' (Invoke-Case 'kata-okuri' $good 'q K i e R u ENTER' $jisyo (NewUser 'ko')) ($KIERU.Substring(0, 2) + (U 0x30EB))
  ExpectNot 'negative-no-okuri' (Invoke-Case 'negative-no-okuri' (Dll 'no-okuri') 'K i e R u ENTER' $jisyo (NewUser 'nok')) $KIERU

  # EUC-JP jisyo: the fixture re-encoded with a coding cookie.
  $euc = Join-Path $work 'behavior-jisyo.eucjp'
  $body = ([IO.File]::ReadAllText($jisyo, $utf8) -split "`n", 2)[1]
  [IO.File]::WriteAllBytes($euc, [Text.Encoding]::GetEncoding(51932).GetBytes(";;; -*- coding: euc-jp -*-`n" + $body))
  Expect 'eucjp' (Invoke-Case 'eucjp' $good 'K a n a SPACE ENTER' $euc (NewUser 'euc')) $KANA
  ExpectNot 'negative-no-euc' (Invoke-Case 'negative-no-euc' (Dll 'no-euc') 'K a n a SPACE ENTER' $euc (NewUser 'neuc')) $KANA

  # Learning: commit the second candidate, reopen (new process, same user
  # jisyo) and the committed candidate must come first.
  $user = NewUser 'learn'
  Expect 'learn-commit' (Invoke-Case 'learn-1' $good 'K a n a SPACE SPACE ENTER' $jisyo $user) $KANA2
  Expect 'learn-reopen-order' (Invoke-Case 'learn-2' $good 'K a n a SPACE ENTER' $jisyo $user) $KANA2
  $userNo = NewUser 'nolearn'
  [void](Invoke-Case 'negative-no-learn-1' (Dll 'no-learn') 'K a n a SPACE SPACE ENTER' $jisyo $userNo)
  ExpectNot 'negative-no-learn' (Invoke-Case 'negative-no-learn-2' (Dll 'no-learn') 'K a n a SPACE ENTER' $jisyo $userNo) $KANA2

  # Registration: no candidate for the reading -> type the word, Enter
  # registers it and commits it once.
  $TESUTO = U 0x3066,0x3059,0x3068
  $userReg = NewUser 'reg'
  Expect 'register' (Invoke-Case 'register-1' $good 'P a p a p a SPACE t e s u t o ENTER' $jisyo $userReg) $TESUTO
  # The registered word is now a candidate (persisted in the user jisyo).
  Expect 'register-reopen' (Invoke-Case 'register-2' $good 'P a p a p a SPACE ENTER' $jisyo $userReg) $TESUTO
  # Inner conversion inside registration commits once, like registration-inner-commit.
  $inner = $KANA + (U 0x304B,0x3093,0x3058)
  Expect 'register-inner-commit' (Invoke-Case 'register-inner' $good 'P a p a p a SPACE K a n a SPACE ENTER K a n j i SPACE ENTER ENTER' $jisyo (NewUser 'regin')) $inner
  # C-g cancels back to the reading; Enter then commits the reading itself.
  $PAPI = U 0x3071,0x3071,0x3074
  Expect 'register-cancel' (Invoke-Case 'register-cancel' $good 'P a p a p i SPACE t e CTRLG ENTER' $jisyo (NewUser 'regc')) $PAPI
  # After cancelling twice the word was not learned: the same reading enters
  # registration again, and Enter on the empty draft falls back to the reading.
  $regUser = NewUser 'regc2'
  Expect 'register-cancel-not-learned' (Invoke-Case 'register-cancel-2' $good 'P a p a p i SPACE t e CTRLG CTRLG P a p a p i SPACE ENTER' $jisyo $regUser) ((U 0x25BD) + $PAPI)

  # Live-style configuration: no environment variables, only the harness
  # private registry key (DictionaryFiles / SkkServEnable / SkkServPort).
  Expect 'registry-dictionary' (Invoke-Case 'registry-dict' $good 'K a n a SPACE ENTER' '' (NewUser 'rg1') -RegistryConfig -HarnessArgs @('-DictionaryFilesPath', $jisyo)) $KANA
  # Negative control: the same run with an empty DictionaryFiles value has no
  # candidate for the reading, so the conversion text must differ.
  ExpectNot 'negative-registry-empty' (Invoke-Case 'registry-empty' $good 'K a n a SPACE ENTER' '' (NewUser 'rg2') -RegistryConfig -HarnessArgs @('-EmptyDictionaryFiles')) $KANA

  # skkserv: a fake server (the sk1 fixture, loopback ports 31100-31199) is the
  # only source of the candidate for a reading missing from the file jisyo.
  $port = 31100 + (Get-Random -Maximum 40)
  $fixture = Start-Process python -WindowStyle Hidden -PassThru -ArgumentList @('-u', ('"' + (Join-Path $PSScriptRoot 'sk1-skkserv-fixture.py') + '"'), '--port', $port)
  try {
    Start-Sleep -Seconds 1
    $SERVER_ONLY = 'serverOnly'
    $nazo = 'N a z o SPACE ENTER'
    Expect 'skkserv' (Invoke-Case 'skkserv' $good $nazo $jisyo (NewUser 'srv') "127.0.0.1:$port") $SERVER_ONLY
    # The server's candidate list is appended after the file jisyo candidates.
    Expect 'skkserv-file-first' (Invoke-Case 'skkserv-file-first' $good 'K a n a SPACE ENTER' $jisyo (NewUser 'srv2') "127.0.0.1:$port") $KANA
    # Same server selected through the registry (SkkServEnable=1, host 127.0.0.1, SkkServPort), no env var.
    Expect 'skkserv-registry' (Invoke-Case 'skkserv-registry' $good $nazo '' (NewUser 'srvr') -RegistryConfig -HarnessArgs @('-SkkServEnable', '1', '-SkkServPort', "$port")) $SERVER_ONLY
    ExpectNot 'negative-skkserv-registry-disabled' (Invoke-Case 'skkserv-registry-off' $good $nazo '' (NewUser 'srvo') -RegistryConfig -HarnessArgs @('-SkkServPort', "$port")) $SERVER_ONLY
    ExpectNot 'negative-no-server' (Invoke-Case 'negative-no-server' (Dll 'no-server') $nazo $jisyo (NewUser 'nsrv') "127.0.0.1:$port") $SERVER_ONLY
  } finally { Stop-Process -Id $fixture.Id -ErrorAction SilentlyContinue }
  # Server down (nothing listens on the port): no hang, the file jisyo still works.
  $down = 31150 + (Get-Random -Maximum 40)
  $sw = [Diagnostics.Stopwatch]::StartNew()
  $r = Invoke-Case 'skkserv-down' $good 'K a n a SPACE ENTER' $jisyo (NewUser 'srvd') "127.0.0.1:$down"
  Expect 'skkserv-down-file-jisyo' $r $KANA
  ExpectNot 'skkserv-down-no-candidate' (Invoke-Case 'skkserv-down-2' $good $nazo $jisyo (NewUser 'srvd2') "127.0.0.1:$down") $SERVER_ONLY
}
finally {
  Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue
}

if ($failed) { Write-Host "RESULT FAIL ($failed case(s))"; exit 1 }
Write-Host 'RESULT PASS'
exit 0
