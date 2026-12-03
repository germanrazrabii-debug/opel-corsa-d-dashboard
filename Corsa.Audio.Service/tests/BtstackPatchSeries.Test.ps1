$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$script = Get-Content -LiteralPath (Join-Path $root 'installer\build-btstack.ps1') -Raw

foreach ($patch in '0001-corsa-mercusys-worker.patch', '0002-corsa-worker-overlapped-queue.patch', '0003-corsa-addressed-connection-state.patch', '0009-corsa-admitted-source-session.patch', '0010-corsa-owner-acl-cleanup.patch', '0011-corsa-advertised-name.patch') {
    if ($script -notmatch [regex]::Escape($patch)) { throw "Build script does not verify/apply $patch." }
}

if ($script -notmatch '\$patchSeries\s*=\s*@\(') { throw 'Build script must declare the ordered patch series.' }
if ($script -notmatch 'foreach\s*\(\$patch\s+in\s+\$patchSeries\)') { throw 'Build script must apply every patch in order.' }
if ($script -notmatch 'incomplete Corsa patch series') { throw 'Build script must reject a partially applied patch series.' }
if ($script -notmatch '\$overlappedWriterApplied\s*=\s*\(Test-Path[^\r\n]+\)\s+-and') { throw 'Build script must parenthesize Test-Path before combining it with -and.' }
if ($script -notmatch '\$ownerAclCleanupApplied\s*=') { throw 'Build script must detect whether the Owner ACL-cleanup patch is applied.' }
if ($script -notmatch '\$advertisedNameApplied\s*=') { throw 'Build script must require the Mad dog advertised-name patch.' }

$admittedSession = Get-Content -LiteralPath (Join-Path $root 'native\third_party\btstack\patches\0009-corsa-admitted-source-session.patch') -Raw
if ($admittedSession -notmatch 'corsa_session_generation') { throw 'The worker must tag every admitted source session with a generation.' }
if ($admittedSession -notmatch 'corsa_pending_owner') { throw 'The worker must serialize Owner handover.' }
if ($admittedSession -notmatch 'candidate_rejected') { throw 'The worker must identify rejected candidates.' }
if ($admittedSession -notmatch '00:00:00:00:00:00') { throw 'The worker must prevent a zero-address callback from clearing the active source.' }
if ($admittedSession -notmatch 'gap_register_classic_connection_filter\(corsa_classic_connection_filter\)') { throw 'An active Owner must reject a competing classic ACL connection before any shared A2DP or AVRCP profile is created.' }
if ($admittedSession -match 'gap_disconnect\(hci_event_connection_complete_get_connection_handle\(packet\)\)') { throw 'The worker must not use a late ACL disconnect after connection completion to protect an active Owner stream.' }

$ownerAclCleanup = Join-Path $root 'native\third_party\btstack\patches\0010-corsa-owner-acl-cleanup.patch'
if (-not (Test-Path -LiteralPath $ownerAclCleanup)) { throw 'The worker must include the Owner handover ACL-cleanup patch.' }
$ownerAclCleanupText = Get-Content -LiteralPath $ownerAclCleanup -Raw
if ($ownerAclCleanupText -notmatch 'corsa_disconnect_active_source_acl') { throw 'Owner handover must disconnect the previously active Guest ACL so a later Guest disconnect cannot release the Owner stream.' }
if ($ownerAclCleanupText -notmatch 'HCI_EVENT_DISCONNECTION_COMPLETE') { throw 'The worker must retire an ACL handle when its peer disconnects.' }
$advertisedName = Join-Path $root 'native\third_party\btstack\patches\0011-corsa-advertised-name.patch'
$advertisedNameText = Get-Content -LiteralPath $advertisedName -Raw
if ($advertisedNameText -notmatch 'gap_set_local_name\("Mad dog"\)') { throw 'The worker must advertise the exact Bluetooth endpoint name Mad dog.' }
if ($advertisedNameText -notmatch 'endpointName.*Mad dog') { throw 'The worker must report its configured Bluetooth endpoint name.' }

Write-Output 'PASS: build script declares and applies the complete patch series.'
