$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$patch = Join-Path $root 'native\third_party\btstack\patches\0002-corsa-worker-overlapped-queue.patch'

if (-not (Test-Path -LiteralPath $patch)) { throw 'Final overlapped writer patch is missing.' }
$content = Get-Content -LiteralPath $patch -Raw
$added = (($content -split "`r?`n") | Where-Object { $_.StartsWith('+') -and -not $_.StartsWith('+++') }) -join "`n"

foreach ($required in @(
    'FILE_FLAG_OVERLAPPED',
    'corsa_worker_bridge_writer',
    'GetOverlappedResult',
    'CancelIoEx',
    'WaitForSingleObject(overlap.hEvent, 5000)',
    'corsa_worker_bridge_shutdown')) {
    if ($content -notmatch [regex]::Escape($required)) { throw "Missing required bounded writer behavior: $required" }
}

if ($added -match 'WriteFile\(corsa_pipe, frame') { throw 'HCI-thread emit path still writes directly to the pipe.' }
if ($added -match 'WaitForSingleObject\([^\r\n]*INFINITE') { throw 'Writer patch contains an unbounded wait.' }

Write-Output 'PASS: outbound frames use the bounded overlapped writer path.'
