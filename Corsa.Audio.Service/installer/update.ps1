[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$PackageRoot,
    [switch]$DryRun
)

$ErrorActionPreference = 'Stop'
$serviceName = 'CorsaAudioService'
$stateRoot = Join-Path $env:ProgramData 'CorsaAudio'
$resolvedPackage = (Resolve-Path -LiteralPath $PackageRoot).Path
$manifestPath = Join-Path $resolvedPackage 'package-manifest.json'
$workerPath = Join-Path $resolvedPackage 'Corsa.Audio.Bluetooth.exe'
$servicePath = Join-Path $resolvedPackage 'CorsaAudioService.exe'
if (-not (Test-Path -LiteralPath $manifestPath)) { throw "Package manifest missing: $manifestPath" }
if (-not (Test-Path -LiteralPath $workerPath)) { throw "Worker executable missing: $workerPath" }
if (-not (Test-Path -LiteralPath $servicePath)) { throw "Service executable missing: $servicePath" }
$manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
$actualWorkerHash = (Get-FileHash -LiteralPath $workerPath -Algorithm SHA256).Hash
if ($manifest.workerSha256 -ne $actualWorkerHash) { throw 'Package worker hash does not match package-manifest.json.' }

$service = Get-CimInstance Win32_Service -Filter "Name='$serviceName'" -ErrorAction Stop
if ($service.PathName -notmatch '^(?:"(?<exe>[^"]+)"|(?<exe>\S+))') { throw 'Cannot parse the installed service executable path.' }
$installedExecutable = $Matches.exe
$destination = Split-Path -Parent $installedExecutable
$resolvedStateRoot = [IO.Path]::GetFullPath($stateRoot).TrimEnd('\')
$resolvedDestination = [IO.Path]::GetFullPath($destination).TrimEnd('\')
if (-not $resolvedDestination.StartsWith($resolvedStateRoot + '\', [StringComparison]::OrdinalIgnoreCase)) {
    throw "Refusing to update a service outside ${resolvedStateRoot}: $resolvedDestination"
}

$stamp = [DateTimeOffset]::UtcNow.ToString('yyyyMMdd-HHmmss')
$staging = Join-Path $stateRoot "staging-update-$stamp"
$backupRoot = Join-Path $stateRoot "diagnostics\update-$stamp"
$backupPayload = Join-Path $backupRoot (Split-Path -Leaf $resolvedDestination)
$failedPayload = Join-Path $backupRoot 'failed-package'
if ($DryRun) {
    [pscustomobject]@{
        action = 'update'
        service = $serviceName
        source = $resolvedPackage
        destination = $resolvedDestination
        workerSha256 = $actualWorkerHash
        mutation = $false
    } | ConvertTo-Json -Compress
    return
}

New-Item -ItemType Directory -Force -Path $staging, $backupRoot | Out-Null
Copy-Item -Path (Join-Path $resolvedPackage '*') -Destination $staging -Recurse -Force

$swapped = $false
try {
    Stop-Service -Name $serviceName -Force
    Move-Item -LiteralPath $resolvedDestination -Destination $backupPayload
    Move-Item -LiteralPath $staging -Destination $resolvedDestination
    $swapped = $true
    Start-Service -Name $serviceName
    for ($attempt = 0; $attempt -lt 40; $attempt++) {
        try {
            $health = Invoke-RestMethod -Uri 'http://127.0.0.1:1001/api/v1/health' -TimeoutSec 2
            if ($health.status -eq 'ready') {
                [pscustomobject]@{
                    service = (Get-Service -Name $serviceName).Status.ToString()
                    health = $health.status
                    workerSha256 = (Get-FileHash -LiteralPath (Join-Path $resolvedDestination 'Corsa.Audio.Bluetooth.exe') -Algorithm SHA256).Hash
                    backup = $backupPayload
                } | ConvertTo-Json -Compress
                return
            }
        }
        catch { }
        Start-Sleep -Milliseconds 500
    }
    throw 'CorsaAudioService did not become healthy after update.'
}
catch {
    if ($swapped) {
        Stop-Service -Name $serviceName -Force -ErrorAction SilentlyContinue
        if (Test-Path -LiteralPath $resolvedDestination) { Move-Item -LiteralPath $resolvedDestination -Destination $failedPayload }
        Move-Item -LiteralPath $backupPayload -Destination $resolvedDestination
        Start-Service -Name $serviceName
    }
    throw
}
