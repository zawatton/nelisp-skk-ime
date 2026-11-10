[CmdletBinding()]
param([Parameter(Mandatory)][string]$OldSource)
$ErrorActionPreference='Stop'
Set-StrictMode -Version Latest
$source=Join-Path $PSScriptRoot '../scripts/deploy-live.ps1'
$groups=@('SOURCES','CACHE','RESTART','PUBLICATION','LEARNING')
$names=@($groups | ForEach-Object { 'DDSKK_HOST_POLICY_' + $_ }) + @('DDSKK_HOST_POLICY_SHADOW','DDSKK_HOST_POLICY_EXECUTABLE','DDSKK_HOST_BUNDLE_MANIFEST','DDSKK_POLICY_ENV_TEST_SENTINEL')
$saved=@{}; foreach ($name in $names) { $saved[$name]=[Environment]::GetEnvironmentVariable($name,'Process') }
$key='HKCU:\Software\NativeIME-test-policy-env-' + [guid]::NewGuid().ToString('N')
$checks=0
function Require([bool]$value,[string]$label) { if(-not $value){throw "FAIL $label"};$script:checks++ }
function Invoke-ActualClear([string]$path) {
  $tokens=$null;$errors=$null
  $ast=[Management.Automation.Language.Parser]::ParseFile((Resolve-Path $path),[ref]$tokens,[ref]$errors)
  if($errors.Count){throw 'Source parse failed'}
  $assignment=$ast.Find({param($node) $node -is [Management.Automation.Language.AssignmentStatementAst] -and $node.Left.Extent.Text -eq '$EnvVarsToClear'},$true)
  . ([scriptblock]::Create($assignment.Extent.Text))
  $definition=$ast.Find({param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'Clear-DdskkEnv'},$true)
  . ([scriptblock]::Create($definition.Extent.Text))
  $DryRun=$false
  Clear-DdskkEnv
}
try {
  [void](New-Item -Path $key)
  foreach($group in $groups){[void](New-ItemProperty -Path $key -Name ('HostPolicy'+$group) -Value 1 -PropertyType DWord)}
  foreach($variant in @('old','new')) {
    foreach($group in $groups){[Environment]::SetEnvironmentVariable(('DDSKK_HOST_POLICY_'+$group),'0','Process')}
    $env:DDSKK_HOST_POLICY_SHADOW='1'
    $env:DDSKK_HOST_POLICY_EXECUTABLE='inherited-policy.exe'
    $env:DDSKK_HOST_BUNDLE_MANIFEST='inherited.manifest'
    $env:DDSKK_POLICY_ENV_TEST_SENTINEL='unrelated-custom-setting'
    Invoke-ActualClear $(if($variant -eq 'old'){$OldSource}else{$source})
    $allClear=@($names | Where-Object { $_ -ne 'DDSKK_POLICY_ENV_TEST_SENTINEL' -and $null -ne [Environment]::GetEnvironmentVariable($_,'Process') }).Count -eq 0
    if($variant -eq 'old') { Require (-not $allClear) 'old source genuinely retains policy overrides' }
    else { Require $allClear 'new source clears five overrides shadow and selectors' }
    Require ($env:DDSKK_POLICY_ENV_TEST_SENTINEL -ceq 'unrelated-custom-setting') 'unrelated environment preserved'
    foreach($group in $groups){Require ((Get-ItemPropertyValue $key ('HostPolicy'+$group)) -eq 1) 'registry group authority preserved'}
  }
  Write-Output "PASS deployment policy environment checks=$checks old_source_negative=1 inherited_groups_zero=5 shadow_one=1 processes_started=0"
} finally {
  foreach($name in $names){[Environment]::SetEnvironmentVariable($name,$saved[$name],'Process')}
  Remove-Item -LiteralPath $key -Recurse -Force -ErrorAction SilentlyContinue
}
