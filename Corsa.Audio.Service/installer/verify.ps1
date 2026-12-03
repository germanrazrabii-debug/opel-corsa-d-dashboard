[CmdletBinding()]
param([switch]$DryRun)

$ErrorActionPreference = 'Stop'
if ($DryRun) { '{"action":"verify","mutation":false}'; return }
$service = Get-Service -Name CorsaAudioService -ErrorAction Stop
$health = Invoke-RestMethod -Uri 'http://127.0.0.1:1001/api/v1/health' -TimeoutSec 10
[pscustomobject]@{ service = $service.Status.ToString(); health = $health.status; apiVersion = $health.apiVersion } | ConvertTo-Json -Compress
