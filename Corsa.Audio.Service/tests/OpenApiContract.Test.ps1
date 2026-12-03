$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$program = Get-Content -LiteralPath (Join-Path $root 'src\Corsa.Audio.Service\Program.cs') -Raw
$spec = Get-Content -LiteralPath (Join-Path $root 'api\openapi.yaml') -Raw
$worker = Get-Content -LiteralPath (Join-Path $root 'native\third_party\btstack\patches\0001-corsa-mercusys-worker.patch') -Raw
$policyWorker = Get-Content -LiteralPath (Join-Path $root 'native\third_party\btstack\patches\0009-corsa-admitted-source-session.patch') -Raw

$reads = @('health', 'status', 'capabilities', 'radio', 'discoverability', 'pairing', 'devices', 'policy', 'recovery', 'config', 'output', 'artwork', 'diagnostics', 'logs', 'metadata', 'volumes/source', 'volumes/output')
foreach ($path in $reads) {
    $routeToken = 'MapGet($"{basePath}/' + $path + '"'
    if (-not $program.Contains($routeToken, [StringComparison]::Ordinal)) { throw "Program.cs is missing GET /$path." }
    if ($spec -notmatch "(?m)^  /$([regex]::Escape($path)):\s*$") { throw "OpenAPI is missing /$path." }
}

foreach ($operation in @('devices/connect', 'devices/disconnect', 'devices/reconnect', 'volumes/source', 'volumes/output', 'playback/play', 'playback/pause', 'playback/stop', 'playback/next', 'playback/previous')) {
    if ($worker -notmatch [regex]::Escape("`"$operation`"")) { throw "Worker does not implement documented operation $operation." }
}
if ($policyWorker -notmatch '"policy/owner"') { throw 'Worker does not implement documented operation policy/owner.' }

foreach ($forbidden in @('/worker/restart:', '/service/restart:', '/adapter/reset:', '/config/reload:', '/devices/{bdAddr}:', '/devices/{bdAddr}/owner:', '/devices/{bdAddr}/block:', '/devices/{bdAddr}/forget:')) {
    if ($spec.Contains($forbidden, [StringComparison]::Ordinal)) { throw "OpenAPI advertises non-functional path $forbidden" }
}

foreach ($required in @('health.status', 'поле worker содержит последнее сообщение State', 'WebSocket', 'CommandResult', 'Mad dog')) {
    if ($spec -notmatch [regex]::Escape($required)) { throw "OpenAPI is missing accuracy marker: $required" }
}

Write-Output 'PASS: OpenAPI matches the meaningful Program.cs and worker operations.'
