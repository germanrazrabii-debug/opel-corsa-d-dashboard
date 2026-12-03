$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$source = Get-Content -LiteralPath (Join-Path $root 'src\Corsa.Audio.Service\BluetoothWorkerSupervisor.cs') -Raw

if ($source -notmatch 'startInfo\.WorkingDirectory\s*=\s*Path\.Combine\(Path\.GetDirectoryName\(_workerPath\)!,\s*"firmware"\)') {
    throw 'Bluetooth worker must start from its package firmware directory.'
}

Write-Output 'PASS: the service starts the worker with its firmware directory as working directory.'
