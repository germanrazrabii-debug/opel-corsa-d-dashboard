[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$OutputRoot,
    [string]$BtstackRoot = 'C:\build\corsa-audio\btstack-upstream',
    [string]$PortAudioRoot = 'C:\build\corsa-audio\portaudio',
    [string]$PortAudioLibrary = 'C:\build\corsa-audio\btstack-mercusys\portaudio-static\portaudio.lib'
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$serviceProject = Join-Path $root 'src\Corsa.Audio.Service\Corsa.Audio.Service.csproj'
$cliProject = Join-Path $root 'src\Corsa.Audio.Cli\Corsa.Audio.Cli.csproj'
$worker = Join-Path $root 'native\artifacts\Corsa.Audio.Bluetooth.exe'

& (Join-Path $PSScriptRoot 'build.ps1') -BtstackRoot $BtstackRoot -PortAudioRoot $PortAudioRoot -PortAudioLibrary $PortAudioLibrary
if ($LASTEXITCODE -ne 0) { throw "Build failed with exit code $LASTEXITCODE" }
if (-not (Test-Path -LiteralPath $worker)) { throw "Verified BTstack worker missing: $worker" }

New-Item -ItemType Directory -Force -Path $OutputRoot | Out-Null
& dotnet publish $serviceProject -c Release -r win-x64 --self-contained true -o $OutputRoot
if ($LASTEXITCODE -ne 0) { throw "Service publish failed with exit code $LASTEXITCODE" }
& dotnet publish $cliProject -c Release -r win-x64 --self-contained false -o $OutputRoot
if ($LASTEXITCODE -ne 0) { throw "CLI publish failed with exit code $LASTEXITCODE" }

Copy-Item -LiteralPath $worker -Destination (Join-Path $OutputRoot 'Corsa.Audio.Bluetooth.exe') -Force
Copy-Item -LiteralPath (Join-Path $root 'config') -Destination (Join-Path $OutputRoot 'config') -Recurse -Force
Copy-Item -LiteralPath (Join-Path $root 'api\openapi.yaml') -Destination (Join-Path $OutputRoot 'openapi.yaml') -Force
Copy-Item -LiteralPath (Join-Path $root 'native\third_party\btstack\firmware') -Destination (Join-Path $OutputRoot 'firmware') -Recurse -Force

$manifest = [ordered]@{
    service = 'CorsaAudioService.exe'
    worker = 'Corsa.Audio.Bluetooth.exe'
    workerSha256 = (Get-FileHash -LiteralPath (Join-Path $OutputRoot 'Corsa.Audio.Bluetooth.exe') -Algorithm SHA256).Hash
    api = 'openapi.yaml'
    generatedUtc = [DateTimeOffset]::UtcNow.ToString('O')
}
$manifest | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $OutputRoot 'package-manifest.json') -Encoding UTF8
