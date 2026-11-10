# A runtime is one executable and its two startup companions, never an exe alone.
function Get-NativeImeRuntimeFiles {
  param([Parameter(Mandatory)][string]$Executable, [string]$Manifest,
        [string]$ExpectedSha256)
  $Executable = [IO.Path]::GetFullPath($Executable)
  $files = @(foreach ($suffix in @('', '.cold', '.native-startup.el')) {
    $path = $Executable + $suffix
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { throw "runtime companion missing: $path" }
    [pscustomobject]@{ name=('nelisp.exe' + $suffix); path=$path
      sha256=(Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant() }
  })
  if ($ExpectedSha256 -and $files[0].sha256 -ne $ExpectedSha256.ToLowerInvariant()) {
    throw 'runtime executable hash mismatch'
  }
  if ($Manifest) {
    $record = Get-Content -LiteralPath $Manifest -Raw | ConvertFrom-Json
    if ($record.schema -ne 1 -or @($record.files).Count -ne 3) { throw 'unsupported runtime manifest' }
    foreach ($file in $files) {
      $entry = @($record.files | Where-Object { $_.name -ceq $file.name })
      if ($entry.Count -ne 1 -or $entry[0].sha256 -cne $file.sha256) {
        throw "runtime manifest hash mismatch: $($file.name)"
      }
    }
  }
  return $files
}

function Copy-NativeImeRuntime {
  param([Parameter(Mandatory)][string]$Executable,
        [Parameter(Mandatory)][string]$Directory,
        [string]$Manifest, [string]$ExpectedSha256, [string]$SourceRevision,
        [switch]$DryRun)
  $files = @(Get-NativeImeRuntimeFiles -Executable $Executable -Manifest $Manifest -ExpectedSha256 $ExpectedSha256)
  $Directory = [IO.Path]::GetFullPath($Directory)
  if (Test-Path -LiteralPath $Directory) { throw 'runtime directory must be new and immutable' }
  if ($DryRun) {
    Write-Host "[DRYRUN] would copy verified runtime exe/cold/native-startup and write runtime.json in $Directory"
    return (Join-Path $Directory 'nelisp.exe')
  }
  New-Item -ItemType Directory -Path $Directory -ErrorAction Stop | Out-Null
  foreach ($file in $files) {
    $destination = Join-Path $Directory $file.name
    Copy-Item -LiteralPath $file.path -Destination $destination -ErrorAction Stop
    if ((Get-FileHash -LiteralPath $destination -Algorithm SHA256).Hash.ToLowerInvariant() -cne $file.sha256) {
      throw "copied runtime hash mismatch: $($file.name)"
    }
  }
  $record = [ordered]@{ schema=1; source_revision=$SourceRevision
    files=@($files | Select-Object name,sha256) }
  $manifestPath = Join-Path $Directory 'runtime.json'
  $record | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $manifestPath -Encoding UTF8
  Get-NativeImeRuntimeFiles -Executable (Join-Path $Directory 'nelisp.exe') -Manifest $manifestPath | Out-Null
  return (Join-Path $Directory 'nelisp.exe')
}
