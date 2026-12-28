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

# 1. Stamp version into backend/orbit.h, package.json and package-lock.json
python tools\release_meta.py stamp $ver
if ($LASTEXITCODE) { exit $LASTEXITCODE }

# 2. Run mandatory regression tests (ASan + UBSan) and TypeScript typecheck before building/releasing
python tools\test.py
if ($LASTEXITCODE) { exit $LASTEXITCODE }
node node_modules\typescript\bin\tsc --noEmit
if ($LASTEXITCODE) { exit $LASTEXITCODE }

# 3. Build ELF + repackage TV app ZIP, then verify ELF and byte-identical TV app ZIP
if (-not $SkipBuild) {
    python tools\build.py --ui --pack-tv
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
}

# Locate repackaged TV app ZIP in toolchain
$tvZip = @(
    $env:ORBIT_TOOLCHAIN,
    (Join-Path $Root '..\HomeBrew\_toolchain'),
    (Join-Path $Root '..\..\HomeBrew\_toolchain'),
    (Join-Path $Root '..\_toolchain')
) | Where-Object { $_ -and (Test-Path (Join-Path $_ 'orbit\PPSA99177_1440.zip')) } | Select-Object -First 1
if (-not $tvZip) { throw "PPSA99177_1440.zip not found in toolchain" }
$tvZip = (Resolve-Path (Join-Path $tvZip 'orbit\PPSA99177_1440.zip')).Path

python tools\verify.py --tv-zip $tvZip
if ($LASTEXITCODE) { exit $LASTEXITCODE }

# 4. Rebuild payloads.json, icons.json, and build/SHA256SUMS
python tools\release_meta.py catalog $ver $tvZip
if ($LASTEXITCODE) { exit $LASTEXITCODE }

# 5. Stage, privacy-check, and commit locally (do not push main yet so payloads.json stays intact)
git add -A
python tools\check.py
if ($LASTEXITCODE) { exit $LASTEXITCODE }
git diff --cached --quiet
if ($LASTEXITCODE -ne 0) {
    git commit -m $Message
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
}

# 6. Push tag and publish GitHub Release assets BEFORE pushing main
#    so payloads.json never points to a missing release if gh release create fails.
git tag $tag HEAD
if ($LASTEXITCODE) { exit $LASTEXITCODE }
git push origin "refs/tags/$tag"
if ($LASTEXITCODE) {
    git tag -d $tag | Out-Null
    exit $LASTEXITCODE
}

$elfPath = Join-Path $Root 'orbit_store.elf'
$sumsPath = Join-Path $Root 'build\SHA256SUMS'
if ($NotesFile -and (Test-Path $NotesFile)) {
    gh release create $tag -R $repo --title "Orbit Store 14.00+ $tag" --notes-file $NotesFile $elfPath $tvZip $sumsPath
} else {
    gh release create $tag -R $repo --title "Orbit Store 14.00+ $tag" --notes $Message $elfPath $tvZip $sumsPath
}
if ($LASTEXITCODE) {
    Write-Warning "GitHub Release creation failed; removing tag $tag so main/payloads.json remains untouched."
    git push origin ":refs/tags/$tag"
    git tag -d $tag | Out-Null
    exit 1
}

# 7. Only now publish main (making updated payloads.json live)
git push origin HEAD:main
exit $LASTEXITCODE
