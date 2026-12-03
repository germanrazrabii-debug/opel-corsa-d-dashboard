$ErrorActionPreference = 'Stop'

$inf = Get-Content -LiteralPath (Join-Path $PSScriptRoot '..\installer\winusb-package\CorsaAudioMercusysWinUSB.inf') -Raw

if ($inf -notmatch '\[WinUSB_Install\.NT\.HW\]' -or $inf -notmatch 'DeviceInterfaceGUIDs') {
    throw 'The exact-device WinUSB INF must register a device interface GUID so libusb can enumerate it.'
}

Write-Output 'PASS: WinUSB package registers its device interface GUID.'
