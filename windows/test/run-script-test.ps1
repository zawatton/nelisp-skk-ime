param(
  [Parameter(Mandatory)][string]$TestScript,
  [Parameter(ValueFromRemainingArguments)][string[]]$TestArguments = @()
)
$ErrorActionPreference = 'Stop'
# MSYS can translate an inherited PSModulePath into a POSIX path list.
# Restore this test process's built-ins before loading the private fixture.
$env:PSModulePath = Join-Path $PSHOME 'Modules'
Import-Module (Join-Path $PSHOME 'Modules/Microsoft.PowerShell.Utility/Microsoft.PowerShell.Utility.psd1') -ErrorAction Stop
if ($null -ne $TestArguments -and $TestArguments.Length -gt 0) {
  & $TestScript @TestArguments
} else {
  & $TestScript
}
exit $LASTEXITCODE
