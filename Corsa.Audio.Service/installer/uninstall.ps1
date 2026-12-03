[CmdletBinding()]
param([switch]$DryRun)

$ErrorActionPreference = 'Stop'
if ($DryRun) { '{"action":"uninstall","service":"CorsaAudioService","mutation":false}'; return }
& sc.exe stop CorsaAudioService 2>$null
& sc.exe delete CorsaAudioService
