param([int]$Jobs = 4, [switch]$NativeOnly)
$ErrorActionPreference = 'Stop'
$source = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot 'Build-Environment.ps1')
$state = Enter-CorsaBuildEnvironment -Source $source
$source = $state.Source
$dependencies = $state.Dependencies
$output = $state.Output
$cmake = Join-Path $dependencies 'CMake/bin/cmake.exe'
$python = Join-Path $dependencies 'Python/python.exe'
$qtBin = Join-Path $dependencies 'Qt/6.12.0/mingw_64/bin'
$env:PATH = (Join-Path $dependencies 'MinGW/bin') + ';' + $qtBin + ';' + $env:PATH
$env:PYTHONDONTWRITEBYTECODE = '1'
Push-Location $source
try {
    & $cmake --fresh --preset final-v1-release
    if ($LASTEXITCODE -ne 0) { throw 'CMake configure failed' }
    & $cmake --build --preset final-v1-release --parallel $Jobs
    if ($LASTEXITCODE -ne 0) { throw 'Native build failed' }
    if ($NativeOnly) { return }
    Push-Location (Join-Path $source 'frontend')
    try {
        & $python -B -m PyInstaller --noconfirm --distpath (Join-Path $output 'portable') --workpath (Join-Path $output 'pyinstaller-frontend') Corsa.spec
        if ($LASTEXITCODE -ne 0) { throw 'Frontend build failed' }
    } finally { Pop-Location }
    $package = Join-Path $output 'portable/CAR_PC'
    $backend = Join-Path $package 'backend'
    New-Item -ItemType Directory -Path $backend -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $output 'Release/Corsa_Backend.exe') -Destination $backend
    & (Join-Path $qtBin 'windeployqt.exe') --release --compiler-runtime --no-translations --no-plugins --dir $backend (Join-Path $backend 'Corsa_Backend.exe')
    if ($LASTEXITCODE -ne 0) { throw 'Backend Qt deployment failed' }
    $plugins = Join-Path (Split-Path -Parent $qtBin) 'plugins'
    Copy-Item -LiteralPath (Join-Path $plugins 'networkinformation') -Destination (Join-Path $backend 'networkinformation') -Recurse -Force
    New-Item -ItemType Directory -Path (Join-Path $backend 'tls') -Force | Out-Null
    foreach ($plugin in @('qcertonlybackend.dll','qschannelbackend.dll')) {
        Copy-Item -LiteralPath (Join-Path $plugins "tls/$plugin") -Destination (Join-Path $backend "tls/$plugin") -Force
    }
    New-Item -ItemType Directory -Path (Join-Path $backend 'sqldrivers') -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $plugins 'sqldrivers/qsqlite.dll') -Destination (Join-Path $backend 'sqldrivers/qsqlite.dll') -Force
    Copy-Item -LiteralPath (Join-Path $source 'vehicle.ini.example') -Destination (Join-Path $package 'vehicle.ini.example') -Force
    Copy-Item -LiteralPath (Join-Path $source 'power.ini.example') -Destination (Join-Path $package 'power.ini.example') -Force
    Write-Output "Portable frontend: $package/Corsa_FINAL_V1.exe"
    Write-Output 'Preserve existing runtime display.ini and vehicle.ini during any later deployment.'
} finally { Pop-Location; Exit-CorsaBuildEnvironment $state }
