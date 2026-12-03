$ErrorActionPreference = 'Stop'

$packageScript = Join-Path $PSScriptRoot '..\installer\package.ps1'
$contents = Get-Content -LiteralPath $packageScript -Raw

if ($contents -notmatch 'dotnet publish \$serviceProject -c Release -r win-x64 --self-contained true') {
    throw 'The production service package must be self-contained for a laptop without a preinstalled .NET runtime.'
}

Write-Output 'PASS: service package is self-contained.'
