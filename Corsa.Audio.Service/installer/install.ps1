[CmdletBinding()]
param([Parameter(Mandatory)][string]$PackageRoot, [switch]$DryRun)

$ErrorActionPreference = 'Stop'
$serviceName = 'CorsaAudioService'
$serviceExe = Join-Path $PackageRoot 'CorsaAudioService.exe'
if (-not (Test-Path -LiteralPath $serviceExe)) { throw "Service executable missing: $serviceExe" }
$stateRoot = Join-Path $env:ProgramData 'CorsaAudio'
$configRoot = Join-Path $stateRoot 'config'
$logRoot = Join-Path $stateRoot 'logs'
$diagnosticsRoot = Join-Path $stateRoot 'diagnostics'
if ($DryRun) { [pscustomobject]@{ action = 'install'; service = $serviceName; firewallChanged = $false; mutation = $false } | ConvertTo-Json -Compress; return }
New-Item -ItemType Directory -Force -Path $configRoot, $logRoot, $diagnosticsRoot | Out-Null
& icacls.exe $stateRoot /grant 'SYSTEM:(OI)(CI)F' /T /C | Out-Null
$exampleConfig = Join-Path $PackageRoot 'config\corsa-audio.example.json'
$configPath = Join-Path $configRoot 'corsa-audio.json'
if ((Test-Path -LiteralPath $exampleConfig) -and -not (Test-Path -LiteralPath $configPath)) { Copy-Item -LiteralPath $exampleConfig -Destination $configPath }
& sc.exe create $serviceName binPath= "`"$serviceExe`" --service" start= auto obj= LocalSystem
if ($LASTEXITCODE -ne 0) { throw "sc create failed with exit code $LASTEXITCODE" }
& sc.exe failure $serviceName reset= 86400 actions= restart/3000/restart/5000/restart/10000
& sc.exe start $serviceName
for ($attempt = 0; $attempt -lt 20; $attempt++) {
  try {
    $health = Invoke-WebRequest -UseBasicParsing -Uri 'http://127.0.0.1:1001/api/v1/health' -TimeoutSec 2
    if ($health.StatusCode -eq 200) { return }
  } catch { Start-Sleep -Milliseconds 250 }
}
throw 'CorsaAudioService did not become healthy on port 1001.'
