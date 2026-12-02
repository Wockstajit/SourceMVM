[CmdletBinding()]
param([Parameter(Mandatory = $true)][string]$Destination)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$bundleRoot = [IO.Path]::GetFullPath((Join-Path $repo 'SourceMovieMakerLauncher\bundle'))
$stageRoot = [IO.Path]::GetFullPath((Join-Path $repo 'build\source2-release'))
$target = [IO.Path]::GetFullPath($Destination)
if (-not $target.StartsWith($bundleRoot + '\', [StringComparison]::OrdinalIgnoreCase) -and
    -not $target.StartsWith($stageRoot + '\', [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Demo upgrade helper must be staged inside the launcher bundle or build\source2-release.'
}
$version = '1.0.1'
$expected = 'df5c3a785bbeaf367aa986aec82db8f7805f8d53c1e8a415943b6ed43bacc349'
$url = "https://github.com/ChetdeJong/cs2-demo-upgrade/releases/download/v$version/cs2-demo-upgrade-$version.zip"
$cache = Join-Path $repo 'build\bundle-cache\demo-upgrade'
New-Item -ItemType Directory -Path $cache -Force | Out-Null
$archive = Join-Path $cache "cs2-demo-upgrade-$version.zip"
if (-not (Test-Path -LiteralPath $archive) -or (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash.ToLowerInvariant() -ne $expected) {
    Invoke-WebRequest -UseBasicParsing -Uri $url -OutFile $archive
}
if ((Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash.ToLowerInvariant() -ne $expected) {
    throw 'The demo upgrade archive failed its pinned SHA-256 check.'
}
# Archive and extraction are build-only. The staged folder carries the standalone GPL-3.0 binary,
# its LICENSE, third-party LICENSES, and README with upstream source link.
$unpacked = Join-Path $cache $expected
if (-not (Test-Path -LiteralPath $unpacked)) { Expand-Archive -LiteralPath $archive -DestinationPath $unpacked }
$exe = Join-Path $unpacked 'cs2-demo-upgrade.exe'
if (-not (Test-Path -LiteralPath $exe) -or -not (Test-Path -LiteralPath (Join-Path $unpacked 'LICENSE'))) {
    throw 'Incomplete demo upgrade archive.'
}
New-Item -ItemType Directory -Path $target -Force | Out-Null
Copy-Item -LiteralPath $exe -Destination (Join-Path $target 'cs2-demo-upgrade.exe') -Force
foreach ($name in 'LICENSE', 'README.md') {
    $src = Join-Path $unpacked $name
    if (Test-Path -LiteralPath $src) { Copy-Item -LiteralPath $src -Destination $target -Force }
}
$licenses = Join-Path $unpacked 'LICENSES'
if (Test-Path -LiteralPath $licenses) {
    Copy-Item -LiteralPath $licenses -Destination $target -Recurse -Force
}
Set-Content -LiteralPath (Join-Path $target 'archive.sha256') -Value $expected -Encoding ASCII
$versionOutput = & (Join-Path $target 'cs2-demo-upgrade.exe') --version
if ($LASTEXITCODE -ne 0) { throw 'Staged demo upgrade helper cannot execute.' }
Write-Host ($versionOutput | Select-Object -First 1)
