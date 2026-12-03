$ErrorActionPreference = 'Stop'

$repositoryRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$documents = @(
    (Join-Path $repositoryRoot 'README.md'),
    (Join-Path $repositoryRoot 'AGENTS.md'),
    (Join-Path $repositoryRoot 'Corsa.Audio.Service\README.md'),
    (Join-Path $repositoryRoot 'Corsa.Audio.Service\docs\API.md'),
    (Join-Path $repositoryRoot 'Corsa.Audio.Service\docs\ARCHITECTURE.md')
)

foreach ($document in $documents) {
    if (-not (Test-Path -LiteralPath $document)) { throw "Required document is missing: $document" }
    $text = Get-Content -LiteralPath $document -Raw
    foreach ($match in [regex]::Matches($text, '(?<!\!)\[[^\]]+\]\(([^)]+)\)')) {
        $target = $match.Groups[1].Value
        if ($target -match '^(?:https?://|#)') { continue }
        $pathOnly = ($target -split '#', 2)[0]
        $resolved = Join-Path (Split-Path -Parent $document) $pathOnly
        if (-not (Test-Path -LiteralPath $resolved)) { throw "Broken link in $document -> $target" }
    }
}

$readme = Get-Content -LiteralPath (Join-Path $repositoryRoot 'Corsa.Audio.Service\README.md') -Raw
foreach ($script in @('package.ps1', 'install.ps1', 'update.ps1', 'verify.ps1')) {
    if ($readme -notmatch [regex]::Escape($script)) { throw "README does not document $script." }
    if (-not (Test-Path -LiteralPath (Join-Path $repositoryRoot "Corsa.Audio.Service\installer\$script"))) { throw "Documented script is missing: $script" }
}

$deployedHash = 'EF5335867AD72C1E92AEC6630CC2D14F241D9D7A139F3F15458294526E71CE12'
if ($readme -notmatch $deployedHash) { throw 'README does not record the verified deployed worker hash.' }
if ($readme -notmatch [regex]::Escape('Mad dog')) { throw 'README does not record the advertised endpoint name.' }

Write-Output 'PASS: required documents, local links, commands, endpoint name, and deployed hash are present.'
