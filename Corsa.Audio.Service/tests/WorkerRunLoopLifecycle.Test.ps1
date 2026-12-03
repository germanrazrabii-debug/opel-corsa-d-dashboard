$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$patchPath = Join-Path $root 'native\third_party\btstack\patches\0001-corsa-mercusys-worker.patch'
$patch = Get-Content -LiteralPath $patchPath -Raw

if ($patch -notmatch 'void corsa_worker_bridge_start_heartbeat\(void\)') {
    throw 'Expected a bridge API that starts the heartbeat only after run-loop initialization.'
}

$init = [regex]::Match($patch, '(?s)\+int corsa_worker_bridge_init\(.*?\n\+\}').Value
if ($init -match 'btstack_run_loop_(set_timer|add_timer)') {
    throw 'Bridge initialization must not touch the BTstack run loop before main initializes it.'
}

$working = [regex]::Match($patch, '(?s)        case HCI_STATE_WORKING:.*?corsa_worker_bridge_start_heartbeat\(\)').Value
if ($working -notmatch 'corsa_worker_bridge_start_heartbeat\(\)') {
    throw 'Expected heartbeat startup from the HCI working state.'
}

Write-Host 'Worker run-loop lifecycle tests passed.'
