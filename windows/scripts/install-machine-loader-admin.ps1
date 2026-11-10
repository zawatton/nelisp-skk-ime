[CmdletBinding()]
param(
  [Parameter(Mandatory)][string]$SourceDll,
  [Parameter(Mandatory)][ValidatePattern('^[a-fA-F0-9]{64}$')][string]$ExpectedShimSha256,
  [Parameter(Mandatory)][string]$ProbeExecutable,
  [Parameter(Mandatory)][ValidatePattern('^[a-fA-F0-9]{64}$')][string]$ExpectedProbeSha256,
  [Parameter(Mandatory)][string]$ReceiptPath,
  [switch]$DryRun
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$class = 'Software\Classes\CLSID\{80B44B14-B866-4EF4-A394-4FF1D87D5185}'
$adminSid = 'S-1-5-32-544'
$directorySddl = 'O:BAG:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1200a9;;;BU)(A;OICI;0x1200a9;;;AC)'
$fileSddl = 'O:BAG:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;0x1200a9;;;BU)(A;;0x1200a9;;;AC)'

function Assert-NoReparse([string]$Path) {
  $item = Get-Item -LiteralPath $Path -Force
  while ($null -ne $item) {
    if (($item.Attributes -band [IO.FileAttributes]::ReparsePoint) -ne 0) { throw "Reparse point refused: $($item.FullName)" }
    if ($item -is [IO.FileInfo]) { $item = $item.Directory } else { $item = $item.Parent }
  }
}
function Assert-Hash([string]$Path, [string]$Expected) {
  $actual = (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
  if ($actual -ne $Expected.ToLowerInvariant()) { throw "SHA256 mismatch: $Path" }
  return $actual
}
function Read-Configuration {
  $user = [Microsoft.Win32.RegistryKey]::OpenBaseKey('CurrentUser', 'Registry64')
  $inproc = $user.OpenSubKey("$class\InprocServer32")
  if ($null -eq $inproc) { $user.Dispose(); throw 'Existing per-user shim registration is required' }
  try {
    $state = [ordered]@{ StableShim = [string]$inproc.GetValue(''); ThreadingModel = [string]$inproc.GetValue('ThreadingModel') }
    $settings = $user.OpenSubKey('Software\NativeIME')
    try {
      foreach ($name in @('CoreDll', 'EngineHost', 'EngineExecutable', 'Repository')) {
        $state[$name] = if ($null -eq $settings) { $null } else { $settings.GetValue($name) }
      }
    } finally { if ($settings) { $settings.Dispose() } }
    return $state
  } finally { $inproc.Dispose(); $user.Dispose() }
}
function Assert-MachineClassAbsent {
  $machine = [Microsoft.Win32.RegistryKey]::OpenBaseKey('LocalMachine', 'Registry64')
  try {
    $key = $machine.OpenSubKey($class)
    if ($key) { $key.Dispose(); throw 'Existing machine CLSID refused; no overwrite or idempotency is attempted' }
  } finally { $machine.Dispose() }
}
function Assert-LoaderAcl([string]$Path, [bool]$Directory) {
  Assert-NoReparse $Path
  $acl = Get-Acl -LiteralPath $Path
  if ($acl.GetOwner([Security.Principal.SecurityIdentifier]).Value -ne $adminSid -or -not $acl.AreAccessRulesProtected) {
    throw "Unprotected loader ownership/DACL: $Path"
  }
  $expected = @{ 'S-1-5-18' = 0x1f01ff; 'S-1-5-32-544' = 0x1f01ff; 'S-1-5-32-545' = 0x1200a9; 'S-1-15-2-1' = 0x1200a9 }
  $rules = $acl.GetAccessRules($true, $true, [Security.Principal.SecurityIdentifier])
  if ($rules.Count -ne 4) { throw "Unexpected loader ACE count: $Path" }
  $seen = @{}
  foreach ($rule in $rules) {
    $sid = $rule.IdentityReference.Value
    if (-not $expected.ContainsKey($sid) -or $seen.ContainsKey($sid) -or $rule.IsInherited -or
        $rule.AccessControlType -ne 'Allow' -or [int]$rule.FileSystemRights -ne $expected[$sid] -or
        [int]$rule.InheritanceFlags -ne $(if ($Directory) { 3 } else { 0 }) -or [int]$rule.PropagationFlags -ne 0) {
      throw "Unexpected loader ACE: $Path"
    }
    $seen[$sid] = $true
  }
  return $acl.GetSecurityDescriptorSddlForm('Owner,Group,Access')
}
function Set-LoaderAcl([string]$Path, [bool]$Directory) {
  $acl = if ($Directory) { [Security.AccessControl.DirectorySecurity]::new() } else { [Security.AccessControl.FileSecurity]::new() }
  $acl.SetSecurityDescriptorSddlForm($(if ($Directory) { $directorySddl } else { $fileSddl }))
  Set-Acl -LiteralPath $Path -AclObject $acl
  return Assert-LoaderAcl $Path $Directory
}
function Save-Receipt {
  $bytes = [Text.Encoding]::UTF8.GetBytes(($receipt | ConvertTo-Json -Depth 10))
  $receiptStream.Position = 0; $receiptStream.SetLength(0)
  $receiptStream.Write($bytes, 0, $bytes.Length); $receiptStream.Flush($true)
}

if (-not [Environment]::Is64BitProcess) { throw 'Use a 64-bit PowerShell process' }
$SourceDll = (Get-Item -LiteralPath $SourceDll -Force).FullName
$ProbeExecutable = (Get-Item -LiteralPath $ProbeExecutable -Force).FullName
$ReceiptPath = [IO.Path]::GetFullPath($ReceiptPath)
if (Test-Path -LiteralPath $ReceiptPath) { throw 'Receipt must be a new caller-owned file' }
if (-not (Test-Path -LiteralPath ([IO.Path]::GetDirectoryName($ReceiptPath)) -PathType Container)) { throw 'Receipt parent must already exist' }
$dllHash = Assert-Hash $SourceDll $ExpectedShimSha256
$probeHash = Assert-Hash $ProbeExecutable $ExpectedProbeSha256
$before = Read-Configuration
if ($before.ThreadingModel -cne 'Apartment') { throw 'Existing shim ThreadingModel must be Apartment' }
$stableHash = (Get-FileHash -LiteralPath ([Environment]::ExpandEnvironmentVariables($before.StableShim)) -Algorithm SHA256).Hash.ToLowerInvariant()
Assert-MachineClassAbsent
$programFiles = [Environment]::GetFolderPath([Environment+SpecialFolder]::ProgramFiles)
if (-not $programFiles -or $programFiles -ine $env:ProgramFiles) { throw 'ProgramFiles environment disagrees with the Windows known folder' }
Assert-NoReparse $programFiles
$parentAcl = Get-Acl -LiteralPath $programFiles
$trustedInstaller = ([Security.Principal.NTAccount]::new('NT SERVICE', 'TrustedInstaller')).Translate([Security.Principal.SecurityIdentifier]).Value
$writers = @('S-1-5-18', $adminSid, $trustedInstaller)
if ($parentAcl.GetOwner([Security.Principal.SecurityIdentifier]).Value -notin $writers) { throw 'Untrusted ProgramFiles owner' }
foreach ($rule in $parentAcl.GetAccessRules($true, $true, [Security.Principal.SecurityIdentifier])) {
  if ($rule.AccessControlType -eq 'Allow' -and ([int]$rule.PropagationFlags -band 2) -eq 0 -and
      ([int]$rule.FileSystemRights -band 0xd0156) -ne 0 -and $rule.IdentityReference.Value -notin $writers) {
    throw 'ProgramFiles grants an untrusted writer control over the destination parent'
  }
}
$destination = Join-Path $programFiles ('NeLispIME-loader-' + $dllHash.Substring(0, 16))
$protectedDll = Join-Path $destination 'ddskk-ime.dll'
$protectedProbe = Join-Path $destination 'machine-loader-guard-test.exe'
if (Test-Path -LiteralPath $destination) { throw 'Immutable destination already exists; no overwrite or cleanup is attempted' }
$receipt = [ordered]@{
  Schema = 1; DryRun = [bool]$DryRun; Stage = 'preflight'; Before = $before; StableShimSha256 = $stableHash
  SourceDll = $SourceDll; DllSha256 = $dllHash; ProbeExecutable = $ProbeExecutable; ProbeSha256 = $probeHash
  Destination = $destination; ProtectedDll = $protectedDll; ProtectedProbe = $protectedProbe
  DirectorySddl = $directorySddl; FileSddl = $fileSddl
  MachineClassBefore = 'absent'; CreatedKeys = @(); ReceiptPath = $ReceiptPath
}
if ($DryRun) { $receipt | ConvertTo-Json -Depth 10; return }
$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
if (-not ([Security.Principal.WindowsPrincipal]::new($identity)).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'Apply requires an elevated administrator process' }
$receiptStream = [IO.File]::Open($ReceiptPath, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::Read)
try {
  Save-Receipt
  Assert-MachineClassAbsent
  $null = New-Item -ItemType Directory -Path $destination -ErrorAction Stop
  $receipt.DirectoryAcl = Set-LoaderAcl $destination $true
  [IO.File]::Copy($SourceDll, $protectedDll, $false)
  [IO.File]::Copy($ProbeExecutable, $protectedProbe, $false)
  $receipt.DllAcl = Set-LoaderAcl $protectedDll $false
  $receipt.ProbeAcl = Set-LoaderAcl $protectedProbe $false
  $null = Assert-Hash $protectedDll $dllHash
  $null = Assert-Hash $protectedProbe $probeHash
  $receipt.Stage = 'protected-copies'; Save-Receipt
  $start = [Diagnostics.ProcessStartInfo]::new()
  $start.FileName = $protectedProbe; $start.Arguments = '--activation-denied "' + $protectedDll + '"'
  $start.WorkingDirectory = $destination
  $start.EnvironmentVariables['PATH'] = [Environment]::SystemDirectory
  $start.UseShellExecute = $false; $start.CreateNoWindow = $true
  $start.RedirectStandardOutput = $true; $start.RedirectStandardError = $true
  $process = [Diagnostics.Process]::Start($start)
  try {
    $stdout = $process.StandardOutput.ReadToEndAsync(); $stderr = $process.StandardError.ReadToEndAsync()
    if (-not $process.WaitForExit(15000)) { $process.Kill(); throw 'Owned administrator probe timed out' }
    $receipt.AdminNegative = @{ Exit = $process.ExitCode; Stdout = $stdout.GetAwaiter().GetResult(); Stderr = $stderr.GetAwaiter().GetResult() }
  } finally { $process.Dispose() }
  Save-Receipt
  if ($receipt.AdminNegative.Exit -ne 0 -or $receipt.AdminNegative.Stdout -notmatch '(?m)^PASS actual denied activation hr=80070005 core_loaded=0\s*$') {
    throw 'Protected administrator denial probe failed; machine class was not published'
  }
  $afterConfiguration = Read-Configuration
  if (($before | ConvertTo-Json -Compress) -cne ($afterConfiguration | ConvertTo-Json -Compress)) { throw 'Per-user configuration changed during preflight' }
  $null = Assert-Hash ([Environment]::ExpandEnvironmentVariables($before.StableShim)) $stableHash
  $null = Assert-LoaderAcl $destination $true; $null = Assert-LoaderAcl $protectedDll $false; $null = Assert-LoaderAcl $protectedProbe $false
  $null = Assert-Hash $protectedDll $dllHash; $null = Assert-Hash $protectedProbe $probeHash
  Assert-MachineClassAbsent
  if ('NeLispMachineLoaderRegistry' -as [type]) { throw 'Registry helper type already exists; use a fresh PowerShell process' }
  Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using Microsoft.Win32;
using Microsoft.Win32.SafeHandles;
using System.Runtime.InteropServices;
public static class NeLispMachineLoaderRegistry {
  [DllImport("advapi32.dll", CharSet=CharSet.Unicode)]
  static extern int RegCreateKeyEx(IntPtr key, string path, int reserved, string cls, int options, int access,
    IntPtr security, out SafeRegistryHandle result, out int disposition);
  public static RegistryKey CreateNew(string path) {
    SafeRegistryHandle key; int disposition;
    int error = RegCreateKeyEx(new IntPtr(unchecked((int)0x80000002)), path, 0, null, 0, 0x2011f, IntPtr.Zero, out key, out disposition);
    if (error != 0) throw new Win32Exception(error);
    if (disposition != 1) { key.Dispose(); throw new InvalidOperationException("Machine class appeared concurrently; refusing overwrite"); }
    return RegistryKey.FromHandle(key, RegistryView.Registry64);
  }
}
'@
  $key = [NeLispMachineLoaderRegistry]::CreateNew($class)
  try {
    $receipt.CreatedKeys += "HKLM\$class"; $receipt.Stage = 'new-class-reserved'; Save-Receipt
    $key.SetValue('', 'NeLispIME guarded machine loader', [Microsoft.Win32.RegistryValueKind]::String)
    $inproc = $key.CreateSubKey('InprocServer32')
    try {
      $receipt.CreatedKeys += "HKLM\$class\InprocServer32"; Save-Receipt
      $inproc.SetValue('ThreadingModel', $before.ThreadingModel, [Microsoft.Win32.RegistryValueKind]::String)
      # Publish the executable pointer only after every security check has passed.
      $inproc.SetValue('', $protectedDll, [Microsoft.Win32.RegistryValueKind]::String)
      $receipt.MachineClassAfter = @{ Dll = [string]$inproc.GetValue(''); ThreadingModel = [string]$inproc.GetValue('ThreadingModel') }
      if ($receipt.MachineClassAfter.Dll -cne $protectedDll -or $receipt.MachineClassAfter.ThreadingModel -cne $before.ThreadingModel) {
        throw 'Published machine pointer readback did not match the protected payload'
      }
    } finally { $inproc.Dispose() }
  } finally { $key.Dispose() }
  $receipt.After = Read-Configuration; $receipt.Stage = 'published'; Save-Receipt
  $receipt | ConvertTo-Json -Depth 10
} catch {
  $receipt.Stage = 'failed'; $receipt.Error = $_.Exception.Message; Save-Receipt
  throw
} finally { $receiptStream.Dispose() }
