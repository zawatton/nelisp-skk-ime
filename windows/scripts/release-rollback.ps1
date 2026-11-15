# Builds ONE guarded rollback manifest for a combined native-IME release (host,
# optional core, input-method package, one application). The output is a plain
# schema-1 manifest consumed by the existing Get-NativeImeRollbackComponents /
# Restore-NativeImeComponents; this file contains no restore engine. It reads
# only the selected registry key and never starts a process or opens a pipe.
. (Join-Path $PSScriptRoot 'core-deployment.ps1')

function New-NativeImeReleaseRollbackManifest {
  [CmdletBinding()]
  param(
    [Parameter(Mandatory)][string]$HostManifest,
    [string]$CoreManifest,
    [Parameter(Mandatory)][string]$PackageBackup,
    [Parameter(Mandatory)][string]$ApplicationBackup,
    [string]$Application = 'notepad.exe',
    [Parameter(Mandatory)][string]$InstalledCatalog,
    [string]$RegistryKey = 'HKCU:\Software\NativeIME',
    [Parameter(Mandatory)][string]$OutputPath
  )
  Set-StrictMode -Version Latest
  $ErrorActionPreference = 'Stop'
  $defaultRoot = 'HKCU:\Software\NativeIME'
  $hostLabels = @('CoreDll', 'EngineHost', 'EngineExecutable', 'Repository', 'HostPolicyExecutable', 'HostPolicyBundleManifest')

  function Fail([string]$message) { throw "release rollback manifest rejected: $message" }
  function Prop($object, [string]$name) {
    if ($null -eq $object -or $object -is [string] -or $object -is [ValueType]) { return $null }
    $p = $object.PSObject.Properties[$name]
    if ($p) { return $p }
    return $null
  }
  function Read-Json([string]$path, [string]$what) {
    if (-not $path -or -not (Test-Path -LiteralPath $path -PathType Leaf)) { Fail "$what not found" }
    try { $parsed = Get-Content -LiteralPath $path -Raw -ErrorAction Stop | ConvertFrom-Json -ErrorAction Stop; return [pscustomobject]@{ Data = $parsed } }
    catch { Fail "$what is not valid JSON ($($_.Exception.Message))" }
  }
  function Is-Plain([string]$s) { return $s -and $s -notmatch '[\x00-\x1f]' }
  function Rebase([string]$path, [string]$what) {
    # Only the exact root and Engines\quail, spelled with the default or chosen root.
    if (-not $path) { Fail "$what has no path" }
    foreach ($base in @($defaultRoot, $RegistryKey)) {
      if ($path -ieq $base) { return $RegistryKey }
      if ($path -ieq "$base\Engines\quail") { return "$RegistryKey\Engines\quail" }
    }
    Fail "$what path is outside the selected registry root: $path"
  }
  function Current([string]$path, [string]$name) {
    # Current string value, $null when absent; any other value kind is rejected.
    if (-not (Test-Path -LiteralPath $path)) { return $null }
    $item = Get-Item -LiteralPath $path -ErrorAction Stop
    if (@($item.GetValueNames()) -notcontains $name) { return $null }
    if ($item.GetValueKind($name) -ne [Microsoft.Win32.RegistryValueKind]::String) {
      Fail "current $path\$name is not a REG_SZ string"
    }
    return [string]$item.GetValue($name)
  }
  $merged = [Collections.Generic.List[object]]::new()
  $index = @{}
  function Add-Entry($entry) {
    $k = ($entry.path + '|' + $entry.name).ToLowerInvariant()
    if ($index.ContainsKey($k)) {
      $o = $index[$k]
      if ($o.component -ceq $entry.component -and $o.old -ceq $entry.old -and $o.new -ceq $entry.new -and
          (($null -eq $o.old) -eq ($null -eq $entry.old))) { return }
      Fail "conflicting duplicate entries for $($entry.path)\$($entry.name)"
    }
    $index[$k] = $entry
    $merged.Add($entry)
  }
  function Add-Guarded($record, [string]$what) {
    $list = Prop $record 'components'
    if (-not $list -or @($list.Value).Count -eq 0) { Fail "$what has no components" }
    foreach ($c in @($list.Value)) {
      foreach ($f in 'component', 'path', 'name', 'old', 'new') { if (-not (Prop $c $f)) { Fail "$what entry lacks '$f'" } }
      foreach ($f in 'component', 'path', 'name', 'new') {
        if ($c.$f -isnot [string] -or -not (Is-Plain $c.$f)) { Fail "$what entry '$f' must be a non-empty string" }
      }
      if ($null -ne $c.old -and $c.old -isnot [string]) { Fail "$what entry old value is not a string" }
      if ($c.component -cnotin $hostLabels -or $c.name -cne $c.component) { Fail "$what entry is not a recognized component: $($c.component)/$($c.name)" }
      $path = Rebase $c.path $what
      if ($path -ne $RegistryKey -and $c.component -cnotin @('Repository', 'EngineExecutable')) {
        Fail "$what entry $($c.component) may only live at the registry root"
      }
      $live = Current $path $c.name
      if ($null -eq $live -or $live -cne $c.new) {
        Fail "stale guard: $path\$($c.name) is $(Format-NativeImePointer $live), expected [$($c.new)]"
      }
      Add-Entry ([pscustomobject]@{ component = $c.component; path = $path; name = $c.name; old = $c.old; new = $c.new })
    }
  }

  # ---- validate scalar inputs (nothing is written until all checks pass)
  if ($RegistryKey -cne $defaultRoot -and $RegistryKey -cnotmatch '^HKCU:\\Software\\NativeIME-test-[A-Za-z0-9-]+$') {
    Fail "registry key must be $defaultRoot or HKCU:\Software\NativeIME-test-*"
  }
  if ($Application -cnotmatch '^[A-Za-z0-9][A-Za-z0-9._-]*\.exe$' -or $Application.Contains('..')) { Fail "unsafe application name: $Application" }
  $outputFull = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputPath)
  if (Test-Path -LiteralPath $outputFull) { Fail "output already exists: $outputFull" }
  $outputDir = Split-Path -Parent $outputFull
  if (-not (Test-Path -LiteralPath $outputDir -PathType Container)) { Fail "output directory does not exist: $outputDir" }
  if (-not [IO.Path]::IsPathRooted($InstalledCatalog) -or -not (Is-Plain $InstalledCatalog) -or
      -not (Test-Path -LiteralPath $InstalledCatalog -PathType Leaf)) { Fail "InstalledCatalog must be an existing rooted file: $InstalledCatalog" }
  $packageDir = [IO.Path]::GetDirectoryName([IO.Path]::GetFullPath($InstalledCatalog)).TrimEnd('\') + '\'
  $currentCatalog = Current $RegistryKey 'InputMethodCatalog'
  if ($null -eq $currentCatalog -or $currentCatalog -cne $InstalledCatalog) {
    Fail "InstalledCatalog does not match current $RegistryKey\InputMethodCatalog ($(Format-NativeImePointer $currentCatalog))"
  }

  # ---- host / core manifests
  $hostRecord = (Read-Json $HostManifest 'HostManifest').Data
  if ($null -eq (Prop $hostRecord 'schema') -or $hostRecord.schema -ne 1) { Fail 'HostManifest must be schema 1' }
  Add-Guarded $hostRecord 'HostManifest'
  if ($CoreManifest) {
    $coreRecord = (Read-Json $CoreManifest 'CoreManifest').Data
    if ($null -eq (Prop $coreRecord 'schema') -or $coreRecord.schema -ne 2 -or
        $null -eq (Prop $coreRecord 'core_only') -or $coreRecord.core_only -ne $true) { Fail 'CoreManifest must be a schema 2 core-only manifest' }
    if ($coreRecord.PSObject.Properties['registry_key']) { [void](Rebase ([string]$coreRecord.registry_key) 'CoreManifest') }
    $coreList = Prop $coreRecord 'components'
    if (-not $coreList -or @($coreList.Value).Count -ne 1 -or @($coreList.Value)[0].component -cne 'CoreDll') { Fail 'CoreManifest must contain exactly CoreDll' }
    Add-Guarded $coreRecord 'CoreManifest'
  }

  # ---- package backup: exactly the known eight values
  $known = [ordered]@{
    'InputMethodCatalog' = @('', 'InputMethodCatalog'); 'Repository' = @('\Engines\quail', 'Repository')
    'EngineExecutable' = @('\Engines\quail', 'EngineExecutable'); 'InputMethod' = @('', 'InputMethod')
    'InputMethodBackend' = @('', 'InputMethodBackend'); 'InputMethodModule' = @('', 'InputMethodModule')
    'InputMethodTransport' = @('', 'InputMethodTransport'); 'Engine' = @('', 'Engine')
  }
  $pkg = (Read-Json $PackageBackup 'PackageBackup').Data
  $pkgItems = if (Prop $pkg 'input-methods') { $pkg.'input-methods' } else { $pkg }
  $pkgItems = @($pkgItems)
  $pkgSeen = @{}
  foreach ($e in $pkgItems) {
    foreach ($f in 'path', 'name', 'exists') { if (-not (Prop $e $f)) { Fail "PackageBackup entry lacks '$f'" } }
    if ($e.path -isnot [string] -or $e.name -isnot [string] -or $e.exists -isnot [bool]) { Fail 'PackageBackup entry has wrongly typed path/name/exists' }
    $path = Rebase $e.path 'PackageBackup'
    if (-not $known.Contains($e.name) -or $path -cne ($RegistryKey + $known[$e.name][0])) { Fail "PackageBackup entry is not a known package value: $($e.path)\$($e.name)" }
    $value = $null
    $vp = Prop $e 'value'
    if ($e.exists) {
      if (-not $vp -or $vp.Value -isnot [string]) { Fail "PackageBackup value for $($e.name) is not a string" }
      $value = [string]$vp.Value
    } elseif ($vp -and $null -ne $vp.Value -and $vp.Value -cne '') { Fail "PackageBackup absent value for $($e.name) carries data" }
    if ($pkgSeen.ContainsKey($e.name)) {
      $o = $pkgSeen[$e.name]
      if ($o.old -cne $value -or (($null -eq $o.old) -ne ($null -eq $value))) { Fail "PackageBackup has conflicting duplicate entries for $($e.name)" }
      continue
    }
    $pkgSeen[$e.name] = [pscustomobject]@{ path = $path; old = $value }
  }
  foreach ($name in $known.Keys) { if (-not $pkgSeen.ContainsKey($name)) { Fail "PackageBackup lacks $name" } }
  foreach ($name in $known.Keys) {
    $s = $pkgSeen[$name]
    $live = Current $s.path $name
    if ($null -eq $live) { Fail "current $($s.path)\$name is absent; nothing published to roll back" }
    Add-Entry ([pscustomobject]@{ component = $name; path = $s.path; name = $name; old = $s.old; new = $live })
  }

  # ---- application: backend/module only; PublishState is deliberately untouched
  $app = (Read-Json $ApplicationBackup 'ApplicationBackup').Data
  $appKey = "$RegistryKey\Apps\$Application"
  $appNew = @{}
  foreach ($name in 'InputMethodBackend', 'InputMethodModule') {
    $p = Prop $app $name
    if (-not $p) { Fail "ApplicationBackup lacks $name" }
    if ($null -ne $p.Value -and $p.Value -isnot [string]) { Fail "ApplicationBackup $name is not a string" }
    $live = Current $appKey $name
    if ($null -eq $live) { Fail "current $appKey\$name is absent" }
    $appNew[$name] = $live
    Add-Entry ([pscustomobject]@{ component = "Application$name"; path = $appKey; name = $name; old = $p.Value; new = $live })
  }
  if ($appNew['InputMethodBackend'] -cne 'native') { Fail 'application backend is not native' }
  $module = $appNew['InputMethodModule']
  if (-not [IO.Path]::IsPathRooted($module) -or -not (Test-Path -LiteralPath $module -PathType Leaf) -or
      -not [IO.Path]::GetFullPath($module).StartsWith($packageDir, [StringComparison]::OrdinalIgnoreCase)) {
    Fail "application native module must exist inside the installed package directory: $module"
  }

  # ---- serialize completely in memory, round-trip through the real reader, publish atomically
  $record = [ordered]@{
    schema = 1; release_rollback = $true; registry_key = $RegistryKey; application = $Application
    installed_catalog = $InstalledCatalog; created_at = (Get-Date).ToString('o'); components = @($merged)
  }
  try { $json = $record | ConvertTo-Json -Depth 6 } catch { Fail "cannot serialize manifest ($($_.Exception.Message))" }
  $back = $json | ConvertFrom-Json
  $roundTrip = @(Get-NativeImeRollbackComponents -Record $back -RegistryKey $RegistryKey)
  if ($roundTrip.Count -ne $merged.Count) { Fail 'manifest round-trip lost components' }
  for ($i = 0; $i -lt $merged.Count; $i++) {
    if ($roundTrip[$i].path -cne $merged[$i].path -or $roundTrip[$i].name -cne $merged[$i].name -or
        $roundTrip[$i].new -cne $merged[$i].new -or $roundTrip[$i].old -cne $merged[$i].old) { Fail 'manifest round-trip mismatch' }
  }
  $temp = Join-Path $outputDir ('.' + [IO.Path]::GetFileName($outputFull) + '.' + [guid]::NewGuid().ToString('N') + '.tmp')
  try {
    [IO.File]::WriteAllBytes($temp, [Text.UTF8Encoding]::new($false).GetBytes($json))
    [IO.File]::Move($temp, $outputFull)   # throws if the destination appeared; never overwrites
  } catch {
    Remove-Item -LiteralPath $temp -Force -ErrorAction SilentlyContinue
    Fail "could not publish output ($($_.Exception.Message))"
  }
  [pscustomobject]@{ Path = $outputFull; Components = $merged.Count; Application = $Application }
}
