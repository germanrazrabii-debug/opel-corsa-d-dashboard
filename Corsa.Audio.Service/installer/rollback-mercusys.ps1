[CmdletBinding()]
param(
    [string]$InstanceId = 'USB\VID_2C4E&PID_0115\000000000000',
    [Parameter(Mandatory)][string]$NativeDriverInf,
    [switch]$DryRun
)

$ErrorActionPreference = 'Stop'
$expected = 'USB\VID_2C4E&PID_0115\000000000000'
if ($InstanceId -cne $expected) { throw "Refusing rollback for non-exact instance: $InstanceId" }
if ($DryRun) { [pscustomobject]@{ action = 'rollback'; device = $InstanceId; mutation = $false } | ConvertTo-Json -Compress; return }
if (-not (Test-Path -LiteralPath $NativeDriverInf)) { throw "Native driver INF missing: $NativeDriverInf" }
& pnputil.exe /add-driver $NativeDriverInf /install
if ($LASTEXITCODE -ne 0) { throw "Native driver restore failed with exit code $LASTEXITCODE" }
& pnputil.exe /scan-devices
