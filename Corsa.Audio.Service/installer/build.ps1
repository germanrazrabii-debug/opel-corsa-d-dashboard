[CmdletBinding()]
param(
    [switch]$Clean,
    [string]$BtstackRoot = 'C:\build\corsa-audio\btstack-upstream',
    [string]$PortAudioRoot = 'C:\build\corsa-audio\portaudio',
    [string]$PortAudioLibrary = 'C:\build\corsa-audio\btstack-mercusys\portaudio-static\portaudio.lib'
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$solution = Join-Path $root 'Corsa.Audio.Service.sln'
$nativeSource = Join-Path $root 'native\Corsa.Audio.Bluetooth'
$nativeBuild = Join-Path $root 'native\build'
$btstackArtifactScript = Join-Path $PSScriptRoot 'build-btstack.ps1'
$btstackArtifactRoot = Join-Path $root 'native\artifacts'
$vsDevCmd = 'C:\Program Files\Microsoft Visual Studio\18\Community\Common7\Tools\VsDevCmd.bat'

if (-not (Test-Path -LiteralPath $solution)) { throw "Solution not found: $solution" }
if (-not (Test-Path -LiteralPath $nativeSource)) { throw "Native source not found: $nativeSource" }
if (-not (Test-Path -LiteralPath $vsDevCmd)) { throw "MSVC developer environment not found: $vsDevCmd" }
if (-not (Test-Path -LiteralPath $btstackArtifactScript)) { throw "BTstack build script not found: $btstackArtifactScript" }

if ($Clean -and (Test-Path -LiteralPath $nativeBuild)) {
    Remove-Item -LiteralPath $nativeBuild -Recurse -Force
}

& dotnet build $solution -c Release
if ($LASTEXITCODE -ne 0) { throw "dotnet build failed with exit code $LASTEXITCODE" }

$nativeCommand = "`"$vsDevCmd`" -arch=x64 -host_arch=x64 && cmake -G `"NMake Makefiles`" -S `"$nativeSource`" -B `"$nativeBuild`" && cmake --build `"$nativeBuild`" --config Release"
& cmd.exe /d /c $nativeCommand
if ($LASTEXITCODE -ne 0) { throw "native build failed with exit code $LASTEXITCODE" }

# The bootstrap binary above exercises the independently versioned worker IPC
# frame codec. The shipped worker is the verified BTstack A2DP/AVRCP/SBC/PortAudio
# artifact below, never that bootstrap binary.
& $btstackArtifactScript -BtstackRoot $BtstackRoot -PortAudioRoot $PortAudioRoot -PortAudioLibrary $PortAudioLibrary -VsDevCmd $vsDevCmd -OutputRoot $btstackArtifactRoot
if ($LASTEXITCODE -ne 0) { throw "BTstack audio worker build failed with exit code $LASTEXITCODE" }
$worker = Join-Path $btstackArtifactRoot 'Corsa.Audio.Bluetooth.exe'
if (-not (Test-Path -LiteralPath $worker)) { throw "BTstack worker output missing: $worker" }
