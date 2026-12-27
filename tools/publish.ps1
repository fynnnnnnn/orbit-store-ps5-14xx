# One-click build, verify, commit, push and GitHub Release for Orbit Store (14.00+).
# Usage: .\tools\publish.ps1 -Version 1.0.2 -Message "What changed" [-NotesFile path] [-SkipBuild]
param(
    [Parameter(Mandatory)][string]$Version,
    [Parameter(Mandatory)][string]$Message,
    [string]$NotesFile = "",
    [switch]$SkipBuild
)
$ErrorActionPreference = 'Stop'
$Root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
Set-Location $Root

$ver = $Version.TrimStart('v', 'V')
if ($ver -notmatch '^[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.-]+)?$') {
    throw "Invalid version '$Version' (expected e.g. 1.0.2)"
}
$tag = "v$ver"
$repo = "fynnnnnnn/orbit-store-ps5-14xx"

# 1. Stamp version into backend/orbit.h and package.json
python tools\release_meta.py stamp $ver
if ($LASTEXITCODE) { exit $LASTEXITCODE }

# 2. Build & verify ELF + repackage TV app ZIP
if (-not $SkipBuild) {
    python tools\build.py --ui --pack-tv
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
}
python tools\verify.py
if ($LASTEXITCODE) { exit $LASTEXITCODE }

# Locate repackaged TV app ZIP in toolchain
$tvZip = @(
    $env:ORBIT_TOOLCHAIN,
    (Join-Path $Root '..\HomeBrew\_toolchain'),
    (Join-Path $Root '..\..\HomeBrew\_toolchain'),
    (Join-Path $Root '..\_toolchain')
) | Where-Object { $_ -and (Test-Path (Join-Path $_ 'orbit\PPSA99177_1440.zip')) } | Select-Object -First 1
if (-not $tvZip) { throw "PPSA99177_1440.zip not found in toolchain" }
$tvZip = (Resolve-Path (Join-Path $tvZip 'orbit\PPSA99177_1440.zip')).Path

# 3. Rebuild payloads.json, icons.json, and build/SHA256SUMS
python tools\release_meta.py catalog $ver $tvZip
if ($LASTEXITCODE) { exit $LASTEXITCODE }

# 4. Stage, privacy-check, commit and push
git add -A
python tools\check.py
if ($LASTEXITCODE) { exit $LASTEXITCODE }
git diff --cached --quiet
if ($LASTEXITCODE -ne 0) {
    git commit -m $Message
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
}
git push
if ($LASTEXITCODE) { exit $LASTEXITCODE }

# 5. Publish GitHub Release
$elfPath = Join-Path $Root 'orbit_store.elf'
$sumsPath = Join-Path $Root 'build\SHA256SUMS'
if ($NotesFile -and (Test-Path $NotesFile)) {
    gh release create $tag -R $repo --title "Orbit Store 14.00+ $tag" --notes-file $NotesFile $elfPath $tvZip $sumsPath
} else {
    gh release create $tag -R $repo --title "Orbit Store 14.00+ $tag" --notes $Message $elfPath $tvZip $sumsPath
}
exit $LASTEXITCODE
