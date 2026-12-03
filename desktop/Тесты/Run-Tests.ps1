param([int]$Jobs = 4)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$source = Join-Path $root 'Исходники'
. (Join-Path $source 'tools/Build-Environment.ps1')
$state = Enter-CorsaBuildEnvironment -Source $source
$source = $state.Source
$dependencies = $state.Dependencies
$output = $state.Output
$build = Join-Path $output 'Tests'
$cmake = Join-Path $dependencies 'CMake/bin/cmake.exe'
$ctest = Join-Path $dependencies 'CMake/bin/ctest.exe'
$python = Join-Path $dependencies 'Python/python.exe'
$qtBin = Join-Path $dependencies 'Qt/6.12.0/mingw_64/bin'
$env:PATH = (Join-Path $dependencies 'MinGW/bin') + ';' + $qtBin + ';' + $env:PATH
$env:PYTHONPATH = Join-Path $source 'frontend'
$env:PYTHONDONTWRITEBYTECODE = '1'
$env:QT_QPA_PLATFORM = 'offscreen'
Push-Location $source
try {
    & $cmake --fresh --preset final-v1-release -B $build -DBUILD_TESTING=ON
    if ($LASTEXITCODE -ne 0) { throw 'Test CMake configure failed' }
    & $cmake --build $build --parallel $Jobs
    if ($LASTEXITCODE -ne 0) { throw 'Test native build failed' }
    & $ctest --test-dir $build --output-on-failure
    if ($LASTEXITCODE -ne 0) { throw 'Native tests failed' }
    $helpers = Join-Path $output 'ipc-test-backend'
    New-Item -ItemType Directory -Path $helpers -Force | Out-Null
    foreach ($name in @('Corsa_Backend.exe','frontend_ipc_test.exe','ipc_status_test.exe')) {
        Copy-Item -LiteralPath (Join-Path $build $name) -Destination $helpers -Force
    }
    & (Join-Path $qtBin 'windeployqt.exe') --release --compiler-runtime --no-translations --no-plugins --dir $helpers (Join-Path $helpers 'Corsa_Backend.exe')
    if ($LASTEXITCODE -ne 0) { throw 'IPC helper deployment failed' }
    New-Item -ItemType Directory -Path (Join-Path $helpers 'sqldrivers') -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $dependencies 'Qt/6.12.0/mingw_64/plugins/sqldrivers/qsqlite.dll') -Destination (Join-Path $helpers 'sqldrivers/qsqlite.dll') -Force
    & $python -B -m unittest discover -s (Join-Path $PSScriptRoot 'frontend') -v
    if ($LASTEXITCODE -ne 0) { throw 'Frontend tests failed' }
} finally { Pop-Location; Exit-CorsaBuildEnvironment $state }
