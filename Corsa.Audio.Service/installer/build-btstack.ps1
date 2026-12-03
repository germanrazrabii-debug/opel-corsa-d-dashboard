[CmdletBinding()]
param(
  [Parameter(Mandatory)][string]$BtstackRoot,
  [Parameter(Mandatory)][string]$PortAudioRoot,
  [Parameter(Mandatory)][string]$PortAudioLibrary,
  [string]$VsDevCmd = 'C:\Program Files\Microsoft Visual Studio\18\Community\Common7\Tools\VsDevCmd.bat',
  [string]$OutputRoot = (Join-Path $PSScriptRoot '..\native\artifacts')
)

$ErrorActionPreference = 'Stop'
$expectedCommit = 'd69ae66d090e7a41839d2be3042da318feec6fc4'
$expectedFirmware = '1D7A9597349AD89344FA16C1913D3E39E9A12E966E417CA16871BC79BBE59EDB'
$expectedConfig = '6C28A3F07C6A30ED208C4B64862A23F02B7D93543EA980EDD24DF16BAB45095F'
$resolvedRoot = (Resolve-Path -LiteralPath $BtstackRoot).Path
$moduleRoot = Split-Path -Parent $PSScriptRoot
$patchSeries = @(
    (Join-Path $moduleRoot 'native\third_party\btstack\patches\0001-corsa-mercusys-worker.patch'),
    (Join-Path $moduleRoot 'native\third_party\btstack\patches\0002-corsa-worker-overlapped-queue.patch'),
    (Join-Path $moduleRoot 'native\third_party\btstack\patches\0003-corsa-addressed-connection-state.patch'),
    (Join-Path $moduleRoot 'native\third_party\btstack\patches\0009-corsa-admitted-source-session.patch'),
    (Join-Path $moduleRoot 'native\third_party\btstack\patches\0010-corsa-owner-acl-cleanup.patch'),
    (Join-Path $moduleRoot 'native\third_party\btstack\patches\0011-corsa-advertised-name.patch')
)
$expectedPatchSha256 = @(
    'EABD409039A0B72E8BBC292FFBBB819AD8D4FD60E68F3D815A7A95658F707FFF',
    'E885E98496267245477EA4B2A3861769957FF36139EDB5592F3A6A83A169F308',
    'F1524E283E9C1D78A75931D1B7F5DF03CCA60FD2F8A492F7110792F016235707',
    '882E10B29CCF3334AF887C593F30CFC0A6B45F89CEB2F58835852EF686D9C5AC',
    '31146048C6B214FA87C74FD2BE4075F0636CAAF1EFEF001792DDDB37D871B171',
    '612FA0584BD8145B57359A0CAF9B6EAC52850F649189873700C2DEE2EF465A4C'
)
$head = (& git -C $resolvedRoot rev-parse HEAD).Trim()
if ($head -ne $expectedCommit) { throw "BTstack source must be pinned to $expectedCommit (found $head)." }
$source = Join-Path $resolvedRoot 'port\windows-winusb'
if (-not (Test-Path (Join-Path $source 'CMakeLists.txt'))) { throw "BTstack Windows WinUSB port is missing: $source" }
if ($patchSeries.Count -ne $expectedPatchSha256.Count) { throw 'BTstack patch series/hash count mismatch.' }
for ($patchIndex = 0; $patchIndex -lt $patchSeries.Count; $patchIndex++) {
    $patch = $patchSeries[$patchIndex]
    if (-not (Test-Path -LiteralPath $patch)) { throw "BTstack patch series missing: $patch" }
    if ((Get-FileHash -LiteralPath $patch -Algorithm SHA256).Hash -ne $expectedPatchSha256[$patchIndex]) { throw "BTstack patch hash mismatch: $patch" }
}
$bridgeApplied = Select-String -Path (Join-Path $source 'main.c') -Pattern 'corsa_worker_bridge_init' -Quiet
$overlappedWriterApplied = (Test-Path -LiteralPath (Join-Path $source 'corsa_worker_bridge.c')) -and (Select-String -Path (Join-Path $source 'corsa_worker_bridge.c') -Pattern 'FILE_FLAG_OVERLAPPED' -Quiet)
$ownerAclCleanupApplied = Select-String -Path (Join-Path $resolvedRoot 'example\a2dp_sink_demo.c') -Pattern 'corsa_disconnect_active_source_acl' -Quiet
$advertisedNameApplied = (Select-String -Path (Join-Path $resolvedRoot 'example\a2dp_sink_demo.c') -Pattern 'gap_set_local_name\("Mad dog"\)' -Quiet) -and
    (Select-String -Path (Join-Path $source 'main.c') -Pattern 'endpointName.*Mad dog' -Quiet)
if ($bridgeApplied -and (-not $overlappedWriterApplied -or -not $ownerAclCleanupApplied -or -not $advertisedNameApplied)) { throw 'BTstack source has an incomplete Corsa patch series.' }
if (-not $bridgeApplied) {
    & git -C $resolvedRoot diff --quiet
    if ($LASTEXITCODE -ne 0) { throw 'BTstack base is modified before Corsa patch application.' }
    foreach ($patch in $patchSeries) {
        & git -C $resolvedRoot apply --check $patch
        if ($LASTEXITCODE -ne 0) { throw "BTstack patch does not apply to the pinned base: $patch" }
        & git -C $resolvedRoot apply $patch
        if ($LASTEXITCODE -ne 0) { throw "BTstack patch application failed: $patch" }
    }
}
if (-not (Select-String -Path (Join-Path $resolvedRoot 'chipset\realtek\btstack_chipset_realtek.c') -Pattern 'Mercusys|RTL8761' -Quiet)) { throw 'Mercusys RTL8761BU adaptation is not present after patch application.' }
$firmware = Join-Path $PSScriptRoot '..\native\third_party\btstack\firmware\rtl8761bu_fw'
$config = Join-Path $PSScriptRoot '..\native\third_party\btstack\firmware\rtl8761bu_config'
if ((Get-FileHash -LiteralPath $firmware -Algorithm SHA256).Hash -ne $expectedFirmware) { throw 'RTL8761BU firmware hash mismatch.' }
if ((Get-FileHash -LiteralPath $config -Algorithm SHA256).Hash -ne $expectedConfig) { throw 'RTL8761BU config hash mismatch.' }
if (-not (Select-String -Path (Join-Path $source 'main.c') -Pattern 'corsa_worker_bridge_init' -Quiet)) { throw 'Corsa worker bridge is missing after patch application.' }
if (-not (Select-String -Path (Join-Path $resolvedRoot 'example\a2dp_sink_demo.c') -Pattern 'corsa_worker_command_handler' -Quiet)) { throw 'Corsa demo command handler is missing after patch application.' }
$sourceIdentity = [Convert]::ToHexString([System.Security.Cryptography.SHA256]::HashData([System.Text.Encoding]::UTF8.GetBytes($resolvedRoot))).Substring(0, 16)
$build = Join-Path $OutputRoot "btstack-build-$sourceIdentity"
New-Item -ItemType Directory -Force -Path $OutputRoot | Out-Null
$cmakeCommand = "cmake -G `"NMake Makefiles`" -S `"$source`" -B `"$build`" -DCMAKE_BUILD_TYPE=Release `"-DBTSTACK_PORTAUDIO_ROOT=$PortAudioRoot`" `"-DBTSTACK_PORTAUDIO_LIBRARY=$PortAudioLibrary`" && cmake --build `"$build`" --target a2dp_sink_demo --config Release"
& cmd.exe /d /c "`"$VsDevCmd`" -arch=x64 -host_arch=x64 && $cmakeCommand"
if ($LASTEXITCODE -ne 0) { throw "BTstack CMake configure failed: $LASTEXITCODE" }
$built = Join-Path $build 'a2dp_sink_demo.exe'
if (-not (Test-Path -LiteralPath $built)) { throw "BTstack target missing: $built" }
Copy-Item -LiteralPath $built -Destination (Join-Path $OutputRoot 'Corsa.Audio.Bluetooth.exe') -Force
[pscustomobject]@{ commit = $head; firmwareSha256 = $expectedFirmware; configSha256 = $expectedConfig; output = (Join-Path $OutputRoot 'Corsa.Audio.Bluetooth.exe') } | ConvertTo-Json -Compress
