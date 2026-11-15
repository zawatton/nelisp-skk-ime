# Private test for windows/scripts/live-host-switch.ps1 (Enter-NativeImeGracefulPolicySwitch).
# Unique private pipe/mutex names only; no live pipe, registry, service or process-name use.
# Every fixture child is a hidden PowerShell this test started and stops by exact handle.
# -Mutate: negative control (identity check disabled) -- the wrong-image test must FAIL.
param([string]$FunctionFile = (Join-Path $PSScriptRoot '..\..\scripts\live-host-switch.ps1'), [switch]$Mutate)
$ErrorActionPreference = 'Stop'
$psExe = Join-Path $PSHOME 'powershell.exe'
$work = Join-Path ([IO.Path]::GetTempPath()) ('ddskk-switch-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Path $work | Out-Null
if ($Mutate) {
  $src = Get-Content -Raw -LiteralPath $FunctionFile
  $mut = $src -replace 'if \(-not \$hostMatches\)', 'if ($false)'
  if ($mut -ceq $src) { throw 'mutation did not apply' }
  $FunctionFile = Join-Path $work 'mutated.ps1'
  Set-Content -LiteralPath $FunctionFile -Value $mut -Encoding UTF8
}
. $FunctionFile

$pass = 0; $fail = 0; $children = @()
function Check($name, [bool]$cond) {
  if ($cond) { $script:pass++; Write-Host "PASS $name" } else { $script:fail++; Write-Host "FAIL $name" }
}
function Wait-File($p, $ms) { $sw = [Diagnostics.Stopwatch]::StartNew(); while (-not (Test-Path -LiteralPath $p) -and $sw.ElapsedMilliseconds -lt $ms) { Start-Sleep -Milliseconds 50 }; Test-Path -LiteralPath $p }
function Start-Child($file, $argList) {
  $a = @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', "`"$file`"") + $argList
  $p = Start-Process -FilePath $psExe -ArgumentList $a -WindowStyle Hidden -PassThru
  $null = $p.Handle; $script:children += $p; $p
}

Set-Content -LiteralPath "$work\server.ps1" -Encoding UTF8 -Value @'
param([string]$PipeName,[string]$MutexName,[string]$Ready,[string]$Log,[string]$Reply='OK',[switch]$ReleaseFirst,[switch]$NoHold)
$ErrorActionPreference = 'Stop'
$env:PSModulePath = Join-Path $PSHOME 'Modules'
Import-Module (Join-Path $PSHOME 'Modules/Microsoft.PowerShell.Utility/Microsoft.PowerShell.Utility.psd1')
$m = [Threading.Mutex]::new((-not $NoHold), $MutexName)   # the "host" owns the singleton (unless -NoHold)
$srv = [IO.Pipes.NamedPipeServerStream]::new($PipeName, 'InOut', 1, 'Message', 'Asynchronous')
Set-Content $Ready ([string]$PID)
$deadline = (Get-Date).AddSeconds(60)
while ($true) {
  $ar = $srv.BeginWaitForConnection($null, $null)
  while (-not $ar.AsyncWaitHandle.WaitOne(300)) { if ((Get-Date) -gt $deadline) { exit 3 } }
  $srv.EndWaitForConnection($ar)
  $buf = New-Object byte[] 256
  $n = $srv.Read($buf, 0, 256)
  if ($n -eq 0) { $srv.Disconnect(); continue }
  $msg = [Text.Encoding]::UTF8.GetString($buf, 0, $n)
  Add-Content $Log ('GOT:' + $msg.Replace("`n", '\n'))
  if ($msg -ceq "SHUTDOWN`n") {
    if ($Reply -eq 'HANG') { Start-Sleep 5; exit 0 }
    Start-Sleep -Milliseconds 300
    $r = [Text.Encoding]::UTF8.GetBytes($Reply + "`n"); $srv.Write($r, 0, $r.Length); $srv.Flush(); $srv.WaitForPipeDrain()
    if ($ReleaseFirst) { $m.ReleaseMutex() }
    exit 0                                       # otherwise exits owning it: abandoned
  }
  $srv.Disconnect()
}
'@
Set-Content -LiteralPath "$work\competitor.ps1" -Encoding UTF8 -Value @'
param([string]$Name,[int]$Ms,[string]$Started,[string]$Out)
$ErrorActionPreference = 'Stop'
$env:PSModulePath = Join-Path $PSHOME 'Modules'
Import-Module (Join-Path $PSHOME 'Modules/Microsoft.PowerShell.Utility/Microsoft.PowerShell.Utility.psd1')
$m = [Threading.Mutex]::new($false, $Name)
Set-Content $Started 'x'
$got = $false
try { $got = $m.WaitOne($Ms) } catch [Threading.AbandonedMutexException] { $got = $true }
Set-Content $Out ($(if ($got) { 'acquired' } else { 'timeout' }))
if ($got) { $m.ReleaseMutex() }
'@

function New-Names {
  $id = [guid]::NewGuid().ToString('N').Substring(0, 10)
  $f = @{ Pipe = "ddskk-pstest-$id"; Ready = "$work\$id.ready"; Log = "$work\$id.log"; Id = $id }
  $f.Mutex = 'Local\ddskk-engine-host-' + ('\\.\pipe\' + $f.Pipe).Replace('\', '_')
  $f
}
function New-Fixture([string]$Reply = 'OK', [switch]$ReleaseFirst, [switch]$NoHold) {
  $f = New-Names
  $a = @('-PipeName', $f.Pipe, '-MutexName', "`"$($f.Mutex)`"", '-Ready', "`"$($f.Ready)`"", '-Log', "`"$($f.Log)`"", '-Reply', $Reply)
  if ($ReleaseFirst) { $a += '-ReleaseFirst' }
  if ($NoHold) { $a += '-NoHold' }
  $f.Proc = Start-Child "$work\server.ps1" $a
  if (-not (Wait-File $f.Ready 15000)) { throw 'fake server did not start' }
  $f
}
function Get-Log($f) { if (Test-Path $f.Log) { (Get-Content -Raw $f.Log) } else { '' } }
function Test-MutexAcquirable($f, $ms = 4000) {
  $o = "$work\$($f.Id).comp$([guid]::NewGuid().ToString('N').Substring(0,4))"
  $c = Start-Child "$work\competitor.ps1" @('-Name', "`"$($f.Mutex)`"", '-Ms', $ms, '-Started', "`"$o.s`"", '-Out', "`"$o.o`"")
  if (-not (Wait-File "$o.o" ($ms + 8000))) { return $false }
  (Get-Content -Raw "$o.o").Trim() -eq 'acquired'
}
function Stop-Fixture($f) {   # graceful first; force only the exact child this test created
  if ($f.Proc.HasExited) { return }
  try { $c = [IO.Pipes.NamedPipeClientStream]::new('.', $f.Pipe, 'InOut'); $c.Connect(2000); $c.ReadMode = 'Message'
        $b = [Text.Encoding]::UTF8.GetBytes("SHUTDOWN`n"); $c.Write($b, 0, $b.Length); $c.Flush(); $null = $c.Read((New-Object byte[] 16), 0, 16); $c.Dispose() } catch {}
  if (-not $f.Proc.WaitForExit(8000)) { Write-Host "cleanup: stopping exact test child pid $($f.Proc.Id)"; Stop-Process -Id $f.Proc.Id -Force }
}
function Invoke-Switch($f, $hostPath, $confirm, $timeout = 15000, [bool]$idle = $true) {
  $r = @{ Out = @(); Err = $null }
  try {
    if ($idle) { $r.Out = @(Enter-NativeImeGracefulPolicySwitch -PipeName $f.Pipe -RegisteredHost $hostPath -ConfirmRegisteredHost $confirm -TimeoutMs $timeout -IdleConfirmed) }
    else       { $r.Out = @(Enter-NativeImeGracefulPolicySwitch -PipeName $f.Pipe -RegisteredHost $hostPath -ConfirmRegisteredHost $confirm -TimeoutMs $timeout) }
  }
  catch { $r.Err = $_.Exception.Message }
  $r
}
function Release-All($r) { foreach ($o in $r.Out) { if ($o -is [Threading.Mutex]) { try { $o.ReleaseMutex() } catch {}; $o.Dispose() } } }

try {
  # T1: happy path (host dies holding the singleton -> abandoned), ownership blocks a competitor.
  $f = New-Fixture
  $script:confirmed = 0
  $r = Invoke-Switch $f $psExe { param($h) $script:confirmed++; $true }
  Check 'T1 no error' ($null -eq $r.Err)
  Check 'T1 exactly one pipeline object' ($r.Out.Count -eq 1)
  Check 'T1 object is Mutex' ($r.Out.Count -eq 1 -and $r.Out[0] -is [Threading.Mutex])
  Check 'T1 server got exact SHUTDOWN LF' ((Get-Log $f) -ceq "GOT:SHUTDOWN\n`r`n" -or (Get-Log $f).Trim() -ceq 'GOT:SHUTDOWN\n')
  Check 'T1 server exited gracefully (exit 0)' ($f.Proc.WaitForExit(5000) -and $f.Proc.ExitCode -eq 0)
  Check 'T1 confirm called before shutdown and before return (2x)' ($script:confirmed -eq 2)
  if ($r.Out.Count -eq 1) {
    $o = "$work\t1comp"
    $c = Start-Child "$work\competitor.ps1" @('-Name', "`"$($f.Mutex)`"", '-Ms', 30000, '-Started', "`"$o.s`"", '-Out', "`"$o.o`"")
    $null = Wait-File "$o.s" 15000; Start-Sleep -Milliseconds 1500
    Check 'T1 competitor blocked while held' (-not (Test-Path "$o.o") -and -not $c.HasExited)
    $r.Out[0].ReleaseMutex()
    Check 'T1 competitor acquires after release' ((Wait-File "$o.o" 10000) -and (Get-Content -Raw "$o.o").Trim() -eq 'acquired')
  }
  Release-All @{ Out = @() }; if ($r.Out.Count -eq 1) { $r.Out[0].Dispose() }

  # T2: host releases explicitly before exiting.
  $f = New-Fixture -ReleaseFirst
  $r = Invoke-Switch $f $psExe $null
  Check 'T2 release-mode returns one Mutex' ($null -eq $r.Err -and $r.Out.Count -eq 1 -and $r.Out[0] -is [Threading.Mutex])
  Check 'T2 server exited' ($f.Proc.WaitForExit(5000))
  Release-All $r

  # T3: wrong expected executable -> rejected BEFORE SHUTDOWN (negative control mutates this).
  $f = New-Fixture
  $r = Invoke-Switch $f $env:ComSpec $null
  Check 'T3 wrong host throws' ($null -ne $r.Err -and $r.Err -match 'not the RegisteredHost')
  Check 'T3 no mutex returned' ($r.Out.Count -eq 0)
  Check 'T3 SHUTDOWN never sent' ((Get-Log $f) -notmatch 'SHUTDOWN')
  Check 'T3 server still alive' (-not $f.Proc.HasExited)
  Release-All $r; Stop-Fixture $f

  # T4: ConfirmRegisteredHost says configuration changed after the exit -> error, mutex not leaked.
  $f = New-Fixture
  $script:calls = 0
  $r = Invoke-Switch $f $psExe { $script:calls++; $script:calls -lt 2 }
  Check 'T4 confirm rejection throws' ($null -ne $r.Err -and $r.Err -match 'ConfirmRegisteredHost')
  Check 'T4 no mutex returned' ($r.Out.Count -eq 0)
  Check 'T4 singleton acquirable afterwards' (Test-MutexAcquirable $f)

  # T5: reply other than OK -> error, mutex not leaked.
  $f = New-Fixture -Reply 'NO'
  $r = Invoke-Switch $f $psExe $null
  Check 'T5 bad reply throws' ($null -ne $r.Err -and $r.Err -match 'unexpected SHUTDOWN reply')
  Check 'T5 singleton acquirable afterwards' (Test-MutexAcquirable $f)

  # T6: host never frees the singleton -> bounded wait, no kill by the function.
  $f = New-Fixture -Reply 'HANG'
  $sw = [Diagnostics.Stopwatch]::StartNew()
  $r = Invoke-Switch $f $psExe $null 1500
  Check 'T6 timeout throws' ($null -ne $r.Err -and $r.Err -match 'timed out')
  Check 'T6 bounded (<4s)' ($sw.ElapsedMilliseconds -lt 4000)
  Check 'T6 function did not kill host' (-not $f.Proc.HasExited)
  $null = $f.Proc.WaitForExit(10000)

  # F1: singleton free while a pipe server is alive -> owned Mutex returned, pipe never touched.
  $f = New-Fixture -NoHold
  $script:confirmed = 0
  $r = Invoke-Switch $f $psExe { param($h) $script:confirmed++; $true } 15000 $false
  Check 'F1 free singleton needs no IdleConfirmed' ($null -eq $r.Err)
  Check 'F1 exactly one Mutex returned' ($r.Out.Count -eq 1 -and $r.Out[0] -is [Threading.Mutex])
  Check 'F1 no pipe contact (no request logged)' ((Get-Log $f) -eq '')
  Check 'F1 server untouched and alive' (-not $f.Proc.HasExited)
  Check 'F1 confirm called once before return' ($script:confirmed -eq 1)
  if ($r.Out.Count -eq 1) {
    $o = "$work\f1comp"
    $c = Start-Child "$work\competitor.ps1" @('-Name', "`"$($f.Mutex)`"", '-Ms', 30000, '-Started', "`"$o.s`"", '-Out', "`"$o.o`"")
    $null = Wait-File "$o.s" 15000; Start-Sleep -Milliseconds 1500
    Check 'F1 returned Mutex is owned (competitor blocked)' (-not (Test-Path "$o.o") -and -not $c.HasExited)
    $r.Out[0].ReleaseMutex()
    Check 'F1 competitor acquires after release' ((Wait-File "$o.o" 10000) -and (Get-Content -Raw "$o.o").Trim() -eq 'acquired')
  }
  if ($r.Out.Count -eq 1) { $r.Out[0].Dispose() }
  Stop-Fixture $f

  # F2: no pipe exists at all and the singleton is free -> still succeeds (proves no pipe contact).
  $f = New-Names
  $r = Invoke-Switch $f $psExe $null 1500 $false
  Check 'F2 no pipe, free singleton returns one Mutex' ($null -eq $r.Err -and $r.Out.Count -eq 1 -and $r.Out[0] -is [Threading.Mutex])
  Release-All $r

  # F3: free singleton but the configuration callback rejects -> error, ownership released.
  $f = New-Fixture -NoHold
  $r = Invoke-Switch $f $psExe { $false } 15000 $false
  Check 'F3 free-path rejection throws' ($null -ne $r.Err -and $r.Err -match 'ConfirmRegisteredHost')
  Check 'F3 no mutex returned' ($r.Out.Count -eq 0)
  Check 'F3 singleton acquirable afterwards' (Test-MutexAcquirable $f)
  Check 'F3 pipe never contacted' ((Get-Log $f) -eq '')
  Stop-Fixture $f

  # O1: occupied singleton without -IdleConfirmed -> refused before any pipe contact / SHUTDOWN.
  $f = New-Fixture
  $script:confirmed = 0
  $r = Invoke-Switch $f $psExe { $script:confirmed++; $true } 15000 $false
  Check 'O1 occupied without IdleConfirmed throws' ($null -ne $r.Err -and $r.Err -match 'IdleConfirmed')
  Check 'O1 no mutex returned' ($r.Out.Count -eq 0)
  Check 'O1 SHUTDOWN never sent' ((Get-Log $f) -notmatch 'SHUTDOWN')
  Check 'O1 no request of any kind sent' ((Get-Log $f) -eq '')
  Check 'O1 server still alive' (-not $f.Proc.HasExited)
  Check 'O1 callback not invoked' ($script:confirmed -eq 0)
  Stop-Fixture $f

  # O2: callback rejects BEFORE shutdown -> no SHUTDOWN, host untouched.
  $f = New-Fixture
  $script:calls = 0
  $r = Invoke-Switch $f $psExe { $script:calls++; $false }
  Check 'O2 pre-shutdown rejection throws' ($null -ne $r.Err -and $r.Err -match 'ConfirmRegisteredHost rejected.*before shutdown')
  Check 'O2 no mutex returned' ($r.Out.Count -eq 0)
  Check 'O2 SHUTDOWN never sent' ((Get-Log $f) -notmatch 'SHUTDOWN')
  Check 'O2 server still alive' (-not $f.Proc.HasExited)
  Check 'O2 callback invoked once only' ($script:calls -eq 1)
  Stop-Fixture $f

  # O3: callback raises an error before shutdown -> treated as rejection.
  $f = New-Fixture
  $r = Invoke-Switch $f $psExe { throw 'boom' }
  Check 'O3 callback error throws' ($null -ne $r.Err -and $r.Err -match 'ConfirmRegisteredHost failed.*boom')
  Check 'O3 no mutex returned' ($r.Out.Count -eq 0)
  Check 'O3 SHUTDOWN never sent' ((Get-Log $f) -notmatch 'SHUTDOWN')
  Check 'O3 server still alive' (-not $f.Proc.HasExited)
  Stop-Fixture $f

  # O4: relative RegisteredHost refused before any contact.
  $f = New-Fixture
  $r = Invoke-Switch $f 'powershell.exe' $null
  Check 'O4 relative host path refused' ($null -ne $r.Err -and $r.Err -match 'absolute' -and $r.Out.Count -eq 0)
  Check 'O4 no request sent' ((Get-Log $f) -eq '')
  Stop-Fixture $f
} finally {
  foreach ($p in $children) { if (-not $p.HasExited) { Write-Host "cleanup: stopping exact test child pid $($p.Id)"; Stop-Process -Id $p.Id -Force } }
  foreach ($p in $children) { $null = $p.WaitForExit(3000) }
  try { Remove-Item -LiteralPath $work -Recurse -Force } catch { Write-Host "cleanup: could not remove $work" }
}
Write-Host "RESULT pass=$pass fail=$fail mutate=$([bool]$Mutate)"
exit ([int]($fail -gt 0))
