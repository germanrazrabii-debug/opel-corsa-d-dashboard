[CmdletBinding()]
param(
    [string]$InstanceId = 'USB\VID_2C4E&PID_0115\000000000000',
    [Parameter(Mandatory)][string]$WinUsbInf,
    [Parameter(Mandatory)][string]$NativeDriverInf,
    [switch]$DryRun
)

$ErrorActionPreference = 'Stop'
$expected = 'USB\VID_2C4E&PID_0115\000000000000'
if ($InstanceId -cne $expected) { throw "Refusing non-exact Bluetooth instance: $InstanceId" }
if ($InstanceId -notmatch '^USB\\VID_2C4E&PID_0115\\000000000000$') { throw 'Mercusys VID/PID/instance guard failed.' }
if ($DryRun) {
    [pscustomobject]@{ action = 'bind'; device = $InstanceId; rollbackTask = 'CorsaAudioMercusysRollback'; mutation = $false } | ConvertTo-Json -Compress
    return
}
if (-not (Test-Path -LiteralPath $WinUsbInf)) { throw "WinUSB INF missing: $WinUsbInf" }
if (-not (Test-Path -LiteralPath $NativeDriverInf)) { throw "Native driver INF missing: $NativeDriverInf" }

$device = Get-PnpDevice -InstanceId $InstanceId -ErrorAction Stop
if ($device.InstanceId -ne $expected) { throw 'PnP lookup did not preserve the exact instance.' }
$rollback = Join-Path $PSScriptRoot 'rollback-mercusys.ps1'
$taskName = 'CorsaAudioMercusysRollback'
$argument = "-NoProfile -ExecutionPolicy Bypass -File `"$rollback`" -InstanceId `"$InstanceId`" -NativeDriverInf `"$NativeDriverInf`""

$taskAction = New-ScheduledTaskAction -Execute 'powershell.exe' -Argument $argument
$taskTrigger = New-ScheduledTaskTrigger -Once -At (Get-Date).AddMinutes(5)
Register-ScheduledTask -TaskName $taskName -Action $taskAction -Trigger $taskTrigger -RunLevel Highest -Force | Out-Null
if (-not (Get-ScheduledTask -TaskName $taskName -ErrorAction SilentlyContinue)) { throw 'Scheduled rollback was not created; binding aborted.' }

& pnputil.exe /add-driver $WinUsbInf /install
if ($LASTEXITCODE -ne 0) { throw "WinUSB install failed with exit code $LASTEXITCODE; scheduled rollback remains armed." }
Unregister-ScheduledTask -TaskName $taskName -Confirm:$false
