[CmdletBinding()]
param([string]$WorkDirectory)
# Private-HKCU test: real registry values, real Restore-NativeImeComponents. Never touches HKCU:\Software\NativeIME.
if (-not $WorkDirectory) { $WorkDirectory = Join-Path ([IO.Path]::GetTempPath()) 'nativeime-release-rollback-test' }
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot '../scripts/core-deployment.ps1')
. (Join-Path $PSScriptRoot '../scripts/release-rollback.ps1')
$assertions = 0
$failure = $null
function Require([bool]$condition, [string]$message) {
  if (-not $condition) { throw "FAIL: $message" }
  $script:assertions++
}
$work = Join-Path ([IO.Path]::GetFullPath($WorkDirectory)) ([guid]::NewGuid().ToString('N'))
$keys = [Collections.Generic.List[string]]::new()
New-Item -ItemType Directory -Force $work | Out-Null

function Save-Json($object, [string]$path) { [IO.File]::WriteAllText($path, (ConvertTo-Json -InputObject $object -Depth 8), [Text.UTF8Encoding]::new($false)) }
function Save-JsonArray($items, [string]$path) { [IO.File]::WriteAllText($path, ('[' + ((@($items) | ForEach-Object { ConvertTo-Json -InputObject $_ -Depth 8 -Compress }) -join ',') + ']'), [Text.UTF8Encoding]::new($false)) }
function Clone($object) { return ConvertFrom-Json (ConvertTo-Json -InputObject $object -Depth 8) }
function Set-Str([string]$path, [string]$name, $value) {
  if (-not (Test-Path -LiteralPath $path)) { New-Item -Path $path -Force | Out-Null }
  New-ItemProperty -LiteralPath $path -Name $name -Value $value -PropertyType String -Force | Out-Null
}
function Raw([string]$path, [string]$name) {
  $i = Get-Item -LiteralPath $path
  if (@($i.GetValueNames()) -notcontains $name) { return '<absent>' }
  return [string]$i.GetValue($name)
}
function New-Scenario {
  $s = @{}
  $s.Key = 'HKCU:\Software\NativeIME-test-' + [guid]::NewGuid().ToString('N')
  $keys.Add($s.Key)
  $dir = Join-Path $work ([guid]::NewGuid().ToString('N')); New-Item -ItemType Directory $dir | Out-Null
  $s.Dir = $dir
  $pkg = Join-Path $dir 'new\package'; New-Item -ItemType Directory (Join-Path $pkg 'packages') -Force | Out-Null
  $oldDir = Join-Path $dir 'old'; New-Item -ItemType Directory $oldDir | Out-Null
  $s.Catalog = Join-Path $pkg 'input-methods.ini'; Set-Content -LiteralPath $s.Catalog 'x'
  $s.Module = Join-Path $pkg 'packages\skk-min.dll'; Set-Content -LiteralPath $s.Module 'x'
  $oldCore = Join-Path $oldDir 'old-core.dll'; Set-Content -LiteralPath $oldCore 'x'
  $k = $s.Key; $q = "$k\Engines\quail"; $a = "$k\Apps\notepad.exe"
  $s.Q = $q; $s.App = $a
  # --- original (pre-release) state; InputMethodTransport and HostPolicyBundleManifest absent
  $old = [ordered]@{ CoreDll = $oldCore; EngineHost = 'old-host.exe'; HostPolicyExecutable = 'old-policy.exe'
    InputMethodCatalog = 'old-catalog.ini'; InputMethod = 'old-im'; InputMethodBackend = 'runtime'; InputMethodModule = ''; Engine = 'old-engine' }
  foreach ($n in $old.Keys) { Set-Str $k $n $old[$n] }
  Set-Str $q 'Repository' 'old-repo'; Set-Str $q 'EngineExecutable' 'old-nelisp.exe'
  Set-Str $a 'InputMethodBackend' 'runtime'
  New-ItemProperty -LiteralPath $a -Name PublishState -Value 1 -PropertyType DWord | Out-Null
  $s.Old = $old
  # --- backups captured from the original state, in the real file formats
  $pkgBackup = foreach ($spec in @(@($k, 'InputMethodCatalog'), @($q, 'Repository'), @($q, 'EngineExecutable'), @($k, 'InputMethod'),
      @($k, 'InputMethodBackend'), @($k, 'InputMethodModule'), @($k, 'InputMethodTransport'), @($k, 'Engine'))) {
    $v = Raw $spec[0] $spec[1]
    [ordered]@{ path = $spec[0]; name = $spec[1]; value = $(if ($v -ceq '<absent>') { $null } else { $v }); exists = ($v -cne '<absent>') }
  }
  $s.PackageBackupObj = @($pkgBackup)
  $s.AppBackupObj = [ordered]@{ PublishState = 1; InputMethodBackend = 'runtime'; InputMethodModule = $null }
  # --- simulate the published state
  $newHost = Join-Path $dir 'new-host.exe'; $newCore = Join-Path $dir 'new-core.dll'
  Set-Str $k CoreDll $newCore; Set-Str $k EngineHost $newHost
  Set-Str $k HostPolicyExecutable 'new-policy.exe'; Set-Str $k HostPolicyBundleManifest 'new-bundle.manifest'
  Set-Str $k InputMethodCatalog $s.Catalog; Set-Str $k InputMethod 'ddskk'; Set-Str $k InputMethodBackend 'native'
  Set-Str $k InputMethodModule ''; Set-Str $k InputMethodTransport 'quail'; Set-Str $k Engine 'quail'
  Set-Str $q Repository $pkg; Set-Str $q EngineExecutable (Join-Path $pkg 'nelisp.exe')
  Set-Str $a InputMethodBackend 'native'; Set-Str $a InputMethodModule $s.Module
  $s.HostObj = [ordered]@{ schema = 1; components = @(
      [ordered]@{ component = 'EngineHost'; path = $k; name = 'EngineHost'; old = 'old-host.exe'; new = $newHost },
      [ordered]@{ component = 'HostPolicyExecutable'; path = $k; name = 'HostPolicyExecutable'; old = 'old-policy.exe'; new = 'new-policy.exe' },
      [ordered]@{ component = 'HostPolicyBundleManifest'; path = $k; name = 'HostPolicyBundleManifest'; old = $null; new = 'new-bundle.manifest' }) }
  $s.CoreObj = [ordered]@{ schema = 2; core_only = $true; registry_key = $k; core = $newCore; previous = @{ core = $oldCore }
    components = @([ordered]@{ component = 'CoreDll'; path = $k; name = 'CoreDll'; old = $oldCore; new = $newCore }) }
  $s.Out = Join-Path $dir 'release.json'
  return $s
}
# Writes the (possibly corrupted) input files then invokes the function. $Mutate edits the objects first.
function Invoke-Build($s, [scriptblock]$Mutate, [string]$RawHost, [hashtable]$Override = @{}) {
  $m = @{ Host = (Clone $s.HostObj); Core = (Clone $s.CoreObj); Pkg = @($s.PackageBackupObj | ForEach-Object { Clone $_ }); App = (Clone $s.AppBackupObj) }
  if ($Mutate) { & $Mutate $m }
  $hp = Join-Path $s.Dir 'host.json'; $cp = Join-Path $s.Dir 'core.json'; $pp = Join-Path $s.Dir 'pkg.json'; $ap = Join-Path $s.Dir 'app.json'
  if ($RawHost) { [IO.File]::WriteAllText($hp, $RawHost) } else { Save-Json $m.Host $hp }
  Save-Json $m.Core $cp; Save-JsonArray @($m.Pkg) $pp; Save-Json $m.App $ap
  $splat = @{ HostManifest = $hp; CoreManifest = $cp; PackageBackup = $pp; ApplicationBackup = $ap
    InstalledCatalog = $s.Catalog; RegistryKey = $s.Key; OutputPath = $s.Out }
  foreach ($name in $Override.Keys) { if ($null -eq $Override[$name]) { $splat.Remove($name) } else { $splat[$name] = $Override[$name] } }
  New-NativeImeReleaseRollbackManifest @splat
}
function Expect-Reject([string]$label, $s, [scriptblock]$Mutate, [string]$Pattern, [string]$RawHost, [hashtable]$Override = @{}) {
  $threw = $null
  try { [void](Invoke-Build $s $Mutate $RawHost $Override) } catch { $threw = $_.Exception.Message }
  Require ($null -ne $threw) "$label was not rejected"
  Require ($threw -match 'release rollback manifest rejected') "$label gave no clear diagnostic: $threw"
  Require ($threw -match $Pattern) "$label diagnostic missed /$Pattern/: $threw"
  Require (-not (Test-Path -LiteralPath $s.Out)) "$label left an output file"
  Require (@(Get-ChildItem -LiteralPath (Split-Path $s.Out) -Force | Where-Object { $_.Name -like '*.tmp' }).Count -eq 0) "$label left a temp file"
  Write-Host "ok   reject: $label"
}
function Restore($s, [string]$manifest) {
  $record = Get-Content -LiteralPath $manifest -Raw | ConvertFrom-Json
  $components = @(Get-NativeImeRollbackComponents -Record $record -RegistryKey $s.Key)
  return @(Restore-NativeImeComponents -Components $components 6>&1 | Where-Object { $_ -isnot [Management.Automation.InformationRecord] })
}

try {
  # ---- 1. happy path: build, restore through the genuine generic function, exact original state
  $s = New-Scenario
  $result = Invoke-Build $s
  Require ($result.Path -ceq $s.Out -and (Test-Path -LiteralPath $s.Out)) 'manifest not written'
  $record = Get-Content -LiteralPath $s.Out -Raw | ConvertFrom-Json
  Require ($record.schema -eq 1) 'output is not schema 1'
  $comps = @($record.components)
  Require ($comps.Count -eq 3 + 1 + 8 + 2) "unexpected component count $($comps.Count)"
  foreach ($label in 'EngineHost', 'Repository', 'EngineExecutable', 'HostPolicyExecutable', 'HostPolicyBundleManifest', 'CoreDll') {
    Require (@($comps | Where-Object { $_.component -ceq $label }).Count -eq 1) "component label $label not preserved"
  }
  Require (@($comps | Where-Object { $_.name -eq 'PublishState' }).Count -eq 0) 'PublishState must be omitted'
  Require (@($comps | Where-Object { $_.component -ceq 'EngineHost' })[0].new -ceq (Raw $s.Key 'EngineHost')) 'new pointer not captured'
  $restored = @(Restore $s $s.Out)
  Require ($restored.Count -eq $comps.Count) "restore skipped entries: $($restored.Count)/$($comps.Count)"
  foreach ($n in $s.Old.Keys) { Require ((Raw $s.Key $n) -ceq $s.Old[$n]) "root $n not restored" }
  Require ((Raw $s.Key 'HostPolicyBundleManifest') -ceq '<absent>') 'old-absent policy value was not removed'
  Require ((Raw $s.Key 'InputMethodTransport') -ceq '<absent>') 'old-absent transport was not removed'
  Require ((Raw $s.Q 'Repository') -ceq 'old-repo' -and (Raw $s.Q 'EngineExecutable') -ceq 'old-nelisp.exe') 'quail values not restored'
  Require ((Raw $s.App 'InputMethodBackend') -ceq 'runtime') 'app backend not restored'
  Require ((Raw $s.App 'InputMethodModule') -ceq '<absent>') 'app module not removed'
  $appItem = Get-Item -LiteralPath $s.App
  Require ($appItem.GetValueKind('PublishState') -eq 'DWord' -and [int]$appItem.GetValue('PublishState') -eq 1) 'app PublishState DWORD changed'
  Write-Host 'ok   build + generic restore'

  # ---- 2. unchanged-value guard keeps later user settings
  $s = New-Scenario
  [void](Invoke-Build $s)
  Set-Str $s.Key 'EngineHost' 'user-later-host.exe'
  Set-Str $s.App 'InputMethodBackend' 'user-later'
  Set-Str $s.Q 'Repository' 'user-later-repo'
  [void](Restore $s $s.Out)
  Require ((Raw $s.Key 'EngineHost') -ceq 'user-later-host.exe') 'restore overwrote user EngineHost'
  Require ((Raw $s.App 'InputMethodBackend') -ceq 'user-later') 'restore overwrote user app backend'
  Require ((Raw $s.Q 'Repository') -ceq 'user-later-repo') 'restore overwrote user Repository'
  Require ((Raw $s.Key 'CoreDll') -ceq $s.Old.CoreDll -and (Raw $s.Key 'Engine') -ceq 'old-engine') 'unchanged entries were not restored'
  Write-Host 'ok   later user settings preserved'

  # ---- 3. rejections
  $s = New-Scenario
  Expect-Reject 'wrong InstalledCatalog' $s $null 'InstalledCatalog' $null @{ InstalledCatalog = (Join-Path $s.Dir 'other.ini') }
  Set-Content -LiteralPath (Join-Path $s.Dir 'other.ini') 'x'
  Expect-Reject 'existing-but-different InstalledCatalog' $s $null 'does not match current' $null @{ InstalledCatalog = (Join-Path $s.Dir 'other.ini') }
  Expect-Reject 'unsafe registry key' $s $null 'registry key' $null @{ RegistryKey = 'HKCU:\Software\NativeIME-test-x\..\Other' }
  Expect-Reject 'unsafe application' $s $null 'unsafe application' $null @{ Application = '..\evil.exe' }
  Expect-Reject 'missing application key' $s $null 'absent' $null @{ Application = 'absent.exe' }

  $s = New-Scenario; Set-Str $s.Key 'EngineHost' 'someone-else.exe'
  Expect-Reject 'stale host guard' $s $null 'stale guard.*EngineHost' $null
  $s = New-Scenario; Set-Str $s.Key 'CoreDll' 'someone-else.dll'
  Expect-Reject 'stale core guard' $s $null 'stale guard.*CoreDll' $null
  $s = New-Scenario; Remove-ItemProperty -LiteralPath $s.Key -Name HostPolicyExecutable
  Expect-Reject 'absent guarded host value' $s $null 'stale guard' $null
  $s = New-Scenario; Remove-ItemProperty -LiteralPath $s.Key -Name Engine
  Expect-Reject 'unpublished package value' $s $null 'absent' $null

  $s = New-Scenario
  foreach ($bad in 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run', 'HKLM:\Software\NativeIME', "$($s.Key)\Apps\notepad.exe", "$($s.Key)\..\Other", "$($s.Key)-evil", 'HKCU:\Software\Microsoft') {
    $p = $bad
    Expect-Reject "forbidden host path $bad" $s { param($m) $m.Host.components[0].path = $p } 'outside the selected registry root' $null
  }
  Expect-Reject 'forbidden package path' $s { param($m) $m.Pkg[1].path = $m.Pkg[1].path + '\Sub' } 'outside the selected registry root' $null
  Expect-Reject 'unknown component label' $s { param($m) $m.Host.components[0].component = 'Sumi'; $m.Host.components[0].name = 'Sumi' } 'not a recognized component' $null
  Expect-Reject 'label/name mismatch' $s { param($m) $m.Host.components[0].name = 'Other' } 'not a recognized component' $null
  Expect-Reject 'package unknown value' $s { param($m) $m.Pkg[3].name = 'SettingsExe' } 'not a known package value' $null
  Expect-Reject 'package missing value' $s { param($m) $m.Pkg = @($m.Pkg | Select-Object -First 7) } 'lacks' $null
  Expect-Reject 'package wrong path for name' $s { param($m) $m.Pkg[1].path = $s.Key } 'not a known package value' $null

  Expect-Reject 'package conflicting duplicate' $s { param($m) $d = (ConvertTo-Json -InputObject $m.Pkg[3] | ConvertFrom-Json); $d.value = 'different'; $m.Pkg = @($m.Pkg) + @($d) } 'conflicting duplicate' $null
  Expect-Reject 'host/core conflicting duplicate' $s { param($m) $m.Host.components += [ordered]@{ component = 'CoreDll'; path = $s.Key; name = 'CoreDll'; old = 'other-old.dll'; new = $m.Core.components[0].new } } 'conflicting duplicate' $null
  Expect-Reject 'host duplicate conflicting old' $s { param($m) $c = $m.Host.components[0]; $m.Host.components += [ordered]@{ component = $c.component; path = $c.path; name = $c.name; old = 'x'; new = $c.new } } 'conflicting duplicate' $null

  Expect-Reject 'non-string package value' $s { param($m) $m.Pkg[3].value = 5 } 'not a string' $null
  Expect-Reject 'non-string host old' $s { param($m) $m.Host.components[0].old = 7 } 'not a string' $null
  Expect-Reject 'non-string app value' $s { param($m) $m.App.InputMethodBackend = 3 } 'not a string' $null
  Expect-Reject 'non-bool exists' $s { param($m) $m.Pkg[3].exists = 'true' } 'wrongly typed' $null
  Expect-Reject 'absent value carrying data' $s { param($m) $m.Pkg[6].value = 'x' } 'carries data' $null
  Expect-Reject 'host not schema 1' $s { param($m) $m.Host.schema = 2 } 'schema 1' $null
  Expect-Reject 'core not core-only' $s { param($m) $m.Core.core_only = $false } 'core-only' $null
  Expect-Reject 'app backup lacks module' $s { param($m) $m.App = [ordered]@{ InputMethodBackend = 'runtime' } } 'lacks InputMethodModule' $null
  # Meaningful corrupted input: truncated host manifest JSON.
  $good = Get-Content -LiteralPath (Join-Path $s.Dir 'host.json') -Raw
  Expect-Reject 'truncated host JSON' $s $null 'not valid JSON' ($good.Substring(0, [int]($good.Length / 2)))
  Expect-Reject 'host JSON with shell text only' $s $null 'not valid JSON' '$(Get-Date); {'

  # current registry value kinds
  $s = New-Scenario
  Remove-ItemProperty -LiteralPath $s.Key -Name InputMethod
  New-ItemProperty -LiteralPath $s.Key -Name InputMethod -Value 4 -PropertyType DWord | Out-Null
  Expect-Reject 'current value is DWORD' $s $null 'not a REG_SZ' $null
  $s = New-Scenario
  Remove-ItemProperty -LiteralPath $s.Key -Name EngineHost
  New-ItemProperty -LiteralPath $s.Key -Name EngineHost -Value '%TEMP%\h.exe' -PropertyType ExpandString | Out-Null
  Expect-Reject 'current value is REG_EXPAND_SZ' $s $null 'not a REG_SZ' $null

  # application module outside the installed package, or missing
  $s = New-Scenario
  $outside = Join-Path $s.Dir 'outside.dll'; Set-Content -LiteralPath $outside 'x'
  Set-Str $s.App InputMethodModule $outside
  Expect-Reject 'app module outside package' $s $null 'inside the installed package' $null
  $s = New-Scenario; Remove-Item -LiteralPath $s.Module
  Expect-Reject 'app module missing' $s $null 'inside the installed package' $null
  $s = New-Scenario; Set-Str $s.App InputMethodBackend 'runtime'
  Expect-Reject 'app backend not native' $s $null 'not native' $null

  # existing output: never overwritten
  $s = New-Scenario
  Set-Content -LiteralPath $s.Out 'precious'
  $threw = $null
  try { [void](Invoke-Build $s) } catch { $threw = $_.Exception.Message }
  Require ($threw -match 'output already exists') 'existing output not rejected'
  Require ((Get-Content -LiteralPath $s.Out -Raw).Trim() -ceq 'precious') 'existing output was modified'
  Write-Host 'ok   reject: existing output'
  $s = New-Scenario
  Expect-Reject 'missing output directory' $s $null 'output directory' $null @{ OutputPath = (Join-Path $s.Dir 'nope\x.json') }

  # no core manifest: host + package + app only; CoreDll is simply not part of the rollback
  $s = New-Scenario
  [void](Invoke-Build $s $null $null @{ CoreManifest = $null })
  $record = Get-Content -LiteralPath $s.Out -Raw | ConvertFrom-Json
  Require (@($record.components).Count -eq 13 -and @($record.components | Where-Object { $_.name -eq 'CoreDll' }).Count -eq 0) 'core-less manifest shape wrong'
  [void](Restore $s $s.Out)
  Require ((Raw $s.Key 'CoreDll') -ceq (Join-Path $s.Dir 'new-core.dll') -and (Raw $s.Key 'EngineHost') -ceq 'old-host.exe') 'core-less restore wrong'
  Write-Host 'ok   core-less manifest'

  # real-format paths spelled with the default root are rebased onto the private key, never used as-is
  $s = New-Scenario
  $def = 'HKCU:\Software\NativeIME'
  [void](Invoke-Build $s { param($m) foreach ($c in $m.Host.components) { $c.path = $def }; $m.Core.registry_key = $def; $m.Core.components[0].path = $def; foreach ($e in $m.Pkg) { $e.path = $e.path.Replace($s.Key, $def) } })
  $record = Get-Content -LiteralPath $s.Out -Raw | ConvertFrom-Json
  Require (@($record.components | Where-Object { $_.path -notlike "$($s.Key)*" }).Count -eq 0) 'default-root paths were not rebased to the private key'
  Write-Host 'ok   default-root spelling rebased'
} catch {
  $failure = $_
} finally {
  foreach ($k in $keys) {
    if ($k -match '^HKCU:\\Software\\NativeIME-test-[0-9a-f]{32}$') { Remove-Item -LiteralPath $k -Recurse -Force -ErrorAction SilentlyContinue }
  }
  $cleanupPath = [IO.Path]::GetFullPath($work)
  $cleanupParent = [IO.Path]::GetFullPath($WorkDirectory).TrimEnd([char[]]'\/')
  if (-not [string]::Equals([IO.Path]::GetDirectoryName($cleanupPath), $cleanupParent, [StringComparison]::OrdinalIgnoreCase) -or
      [IO.Path]::GetFileName($cleanupPath) -notmatch '^[0-9a-f]{32}$') {
    throw 'Refusing cleanup outside the owned GUID test directory'
  }
  Remove-Item -LiteralPath $cleanupPath -Recurse -Force -ErrorAction SilentlyContinue
}
if ($failure) {
  Write-Host "$($failure.Exception.Message)"; Write-Host $failure.ScriptStackTrace
  Write-Host "RESULT pass=$assertions fail=1"
  exit 1
}
Write-Host "RESULT pass=$assertions fail=0"
exit 0
