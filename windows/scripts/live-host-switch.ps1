# Graceful native-IME host policy switch (PowerShell 5.1, operator/deployment use).
#
# Enter-NativeImeGracefulPolicySwitch returns the ONE Mutex that the caller owns
# (the host's `Local\ddskk-engine-host-...` singleton). The caller releases it exactly once
# (ReleaseMutex + Dispose) before launching the new host, or in its own finally block after
# an error. Never WaitOne() the returned Mutex again. DryRun, and rechecking the
# host/runtime/repository pointers after this returns, stay the caller's job.
#
#   * Singleton free (WaitOne(0) succeeds, or the old owner died and abandoned it):
#     no host is running. The optional callback is invoked and the owned Mutex is returned
#     with NO pipe contact at all.
#   * Singleton occupied, -IdleConfirmed absent: fail before connecting to the pipe, before
#     SHUTDOWN and before any other live request.
#   * Singleton occupied, -IdleConfirmed present: connect, pin the pipe server's process and
#     verify its image is exactly RegisteredHost, call the callback, send SHUTDOWN, queue for
#     the singleton on this thread while a bounded asynchronous read collects the exact `OK`
#     reply, wait for the process to exit, call the callback again, return the owned Mutex.
#
# No retries and no process is ever killed; every wait is bounded by TimeoutMs.

if (-not ('NativeImeGracefulSwitchNative' -as [type])) {
  Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class NativeImeGracefulSwitchNative {
  [DllImport("kernel32.dll", SetLastError = true)]
  public static extern bool GetNamedPipeServerProcessId(IntPtr pipe, out uint serverPid);
}
'@
}

function Enter-NativeImeGracefulPolicySwitch {
  [CmdletBinding()]
  [OutputType([System.Threading.Mutex])]
  param(
    [Parameter(Mandatory)][ValidateNotNullOrEmpty()][string]$PipeName,
    [Parameter(Mandatory)][ValidateNotNullOrEmpty()][string]$RegisteredHost,
    [scriptblock]$ConfirmRegisteredHost,
    [ValidateRange(1, 600000)][int]$TimeoutMs = 10000,
    [switch]$IdleConfirmed
  )
  if ($PipeName.Contains('\')) { throw 'Enter-NativeImeGracefulPolicySwitch: PipeName must be the bare pipe name' }
  # An absolute drive or UNC path only: never resolve the host against the current directory.
  if ($RegisteredHost -notmatch '^(?:[A-Za-z]:[\\/]|\\\\[^\\]+\\[^\\]+)') {
    throw 'Enter-NativeImeGracefulPolicySwitch: RegisteredHost must be an absolute path'
  }
  $expected = [IO.Path]::GetFullPath($RegisteredHost)
  # Same formula as the host's real singleton (host/main.cpp).
  $mutexName = 'Local\ddskk-engine-host-' + ('\\.\pipe\' + $PipeName).Replace('\', '_')
  $sw = [Diagnostics.Stopwatch]::StartNew()
  $remaining = { [Math]::Max(0, $TimeoutMs - [int]$sw.ElapsedMilliseconds) }
  # Explicit $false or any error from the callback rejects the configuration.
  $confirm = {
    param([string]$When)
    if (-not $ConfirmRegisteredHost) { return }
    try {
      $verdict = @(& { $ErrorActionPreference = 'Stop'; & $ConfirmRegisteredHost $RegisteredHost })
    } catch {
      throw "ConfirmRegisteredHost failed $When`: $($_.Exception.Message)"
    }
    if (@($verdict | Where-Object { $_ -is [bool] -and -not $_ }).Count -gt 0) {
      throw "ConfirmRegisteredHost rejected the configuration $When"
    }
  }

  $pipe = $null; $proc = $null; $mutex = $null; $acquired = $false; $ok = $false; $readTask = $null
  try {
    # 0. The exact existing singleton, first without waiting.
    $mutex = [Threading.Mutex]::new($false, $mutexName)
    try { $acquired = $mutex.WaitOne(0) }
    catch [Threading.AbandonedMutexException] { $acquired = $true }   # old host died holding it: we own it
    if ($acquired) {
      & $confirm 'before returning ownership'
      $ok = $true
      return $mutex        # free: nothing to shut down, no pipe contact
    }
    if (-not $IdleConfirmed) {
      throw "singleton $mutexName is held by a running host and -IdleConfirmed was not given; no pipe contact, no SHUTDOWN sent"
    }

    # 1. Connect (message mode) and identify the ACTUAL server process.
    $pipe = [IO.Pipes.NamedPipeClientStream]::new('.', $PipeName,
      [IO.Pipes.PipeDirection]::InOut, [IO.Pipes.PipeOptions]::Asynchronous)
    $pipe.Connect((& $remaining))
    $pipe.ReadMode = [IO.Pipes.PipeTransmissionMode]::Message
    [uint32]$serverPid = 0
    if (-not [NativeImeGracefulSwitchNative]::GetNamedPipeServerProcessId($pipe.SafePipeHandle.DangerousGetHandle(), [ref]$serverPid)) {
      throw "GetNamedPipeServerProcessId failed (Win32 error $([Runtime.InteropServices.Marshal]::GetLastWin32Error()))"
    }
    # 2. Pin the process handle and verify identity before anything is sent.
    $proc = [Diagnostics.Process]::GetProcessById([int]$serverPid)
    $null = $proc.Handle
    if ($proc.HasExited) { throw "pipe server pid $serverPid already exited" }
    $actual = $proc.MainModule.FileName
    $hostMatches = [string]::Equals([IO.Path]::GetFullPath($actual), $expected, [StringComparison]::OrdinalIgnoreCase)
    if (-not $hostMatches) {
      throw "pipe server pid $serverPid runs [$actual], not the RegisteredHost [$expected]; SHUTDOWN not sent"
    }
    Write-Verbose "verified pipe server pid $serverPid = $actual"
    & $confirm 'before shutdown'

    # 3. Send SHUTDOWN, start the reply read, then queue for ownership immediately
    #    (same thread as the earlier WaitOne(0); the mutex object is not yet owned).
    $bytes = [Text.Encoding]::UTF8.GetBytes("SHUTDOWN`n")
    $pipe.Write($bytes, 0, $bytes.Length)
    $pipe.Flush()
    $buf = [byte[]]::new(4096)
    $readTask = $pipe.ReadAsync($buf, 0, $buf.Length)
    try { $acquired = $mutex.WaitOne((& $remaining)) }
    catch [Threading.AbandonedMutexException] { $acquired = $true }   # old host died holding it: we own it
    if (-not $acquired) { throw "timed out after ${TimeoutMs} ms waiting for singleton $mutexName; graceful shutdown was requested; no kill attempted" }

    # 4. Exact OK reply and exact process exit.
    if (-not $readTask.Wait((& $remaining))) { throw 'timed out waiting for the SHUTDOWN reply' }
    $n = $readTask.GetAwaiter().GetResult()
    $reply = [Text.Encoding]::UTF8.GetString($buf, 0, $n)
    if (-not $pipe.IsMessageComplete -or -not (($reply -ceq 'OK') -or ($reply -ceq "OK`n"))) {
      throw "unexpected SHUTDOWN reply [$($reply.Trim())]"
    }
    if (-not $proc.WaitForExit((& $remaining))) { throw "host pid $serverPid did not exit in time; graceful shutdown was requested; no kill attempted" }

    # 5. Recheck the approved configuration is unchanged.
    & $confirm 'before returning ownership'
    $ok = $true
    return $mutex          # the single, owned mutex; caller releases it once
  } finally {
    if (-not $ok -and $mutex) {
      if ($acquired) { try { $mutex.ReleaseMutex() } catch {} }
      $mutex.Dispose()
    }
    if ($readTask -and $readTask.IsFaulted) { $null = $readTask.Exception }
    if ($pipe) { $pipe.Dispose() }
    if ($proc) { $proc.Dispose() }
  }
}
