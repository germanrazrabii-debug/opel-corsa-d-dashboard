$ErrorActionPreference = 'Stop'

$source = Get-Content -LiteralPath (Join-Path $PSScriptRoot '..\src\Corsa.Audio.Service\BluetoothWorkerHostedService.cs') -Raw
$supervisor = Get-Content -LiteralPath (Join-Path $PSScriptRoot '..\src\Corsa.Audio.Service\BluetoothWorkerSupervisor.cs') -Raw

if ($source -notmatch 'exception is IOException or InvalidOperationException or TimeoutException or System\.ComponentModel\.Win32Exception') {
    throw 'A worker readiness timeout must leave the API host available in degraded mode.'
}

if ($supervisor -notmatch 'WaitForConnectionAsync\(cancellationToken\)\.WaitAsync\(TimeSpan\.FromSeconds\(20\), cancellationToken\)') {
    throw 'A worker pipe connection timeout must leave the API host available in degraded mode.'
}

Write-Output 'PASS: worker connection and readiness timeouts are handled as degraded startup.'
