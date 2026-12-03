$ErrorActionPreference = 'Stop'

$buildScript = Get-Content -LiteralPath (Join-Path $PSScriptRoot '..\installer\build-btstack.ps1') -Raw

if ($buildScript -notmatch '-DCMAKE_BUILD_TYPE=Release') {
    throw 'The NMake worker build must explicitly select Release so the package does not depend on debug CRT DLLs.'
}

Write-Output 'PASS: worker build explicitly selects Release CRT.'
