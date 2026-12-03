function Enter-CorsaBuildEnvironment {
    param([Parameter(Mandatory)][string]$Source)
    $root = Split-Path -Parent $Source
    $paths = [ordered]@{
        Source = $Source
        Dependencies = Join-Path $root 'Зависимости'
        Output = Join-Path $root 'Сборка'
        Tests = Join-Path $root 'Тесты'
    }
    $letters = @('X','W','V','U','R','Q','P','O','N','M','L','K','J','I','H','G','F')
    New-Item -ItemType Directory -Path $paths.Output -Force | Out-Null
    $state = @{ Drives = @(); Environment = @{} }
    try {
        foreach ($name in $paths.Keys) {
            if ($name -eq 'Tests' -and -not (Test-Path -LiteralPath $paths[$name])) { continue }
            $drive = $letters | Where-Object { -not (Test-Path ($_.ToString() + ':/')) } | Select-Object -First 1
            if (-not $drive) { throw 'Four unused drive letters are required for the MinGW Unicode-path workaround.' }
            & "$env:SystemRoot/System32/subst.exe" ($drive + ':') $paths[$name]
            if ($LASTEXITCODE -ne 0) { throw "Cannot create temporary build alias $drive" }
            $state.Drives += ($drive + ':')
            $state[$name] = $drive + ':/'
        }
        foreach ($name in @('PATH','CORSA_DEPENDENCIES_DIR','CORSA_BUILD_DIR','CORSA_TEST_DIR','PYTHONPATH','PYTHONDONTWRITEBYTECODE','QT_QPA_PLATFORM')) {
            $state.Environment[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
        }
        $env:CORSA_DEPENDENCIES_DIR = $state.Dependencies
        $env:CORSA_BUILD_DIR = $state.Output
        $env:CORSA_TEST_DIR = $state.Tests
        $env:PATH = $state.Dependencies + 'MinGW/bin;' + $state.Dependencies + 'Qt/6.12.0/mingw_64/bin;' + $env:PATH
        return $state
    } catch {
        Exit-CorsaBuildEnvironment $state
        throw
    }
}

function Exit-CorsaBuildEnvironment {
    param([Parameter(Mandatory)]$State)
    foreach ($name in $State.Environment.Keys) {
        [Environment]::SetEnvironmentVariable($name, $State.Environment[$name], 'Process')
    }
    foreach ($drive in $State.Drives) {
        & "$env:SystemRoot/System32/subst.exe" $drive /D
    }
}
