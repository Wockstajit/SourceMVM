[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Demo,
    [Parameter(Mandatory)][ValidatePattern('^[0-9]{17}$')][string]$SteamId,
    [Parameter(Mandatory)][ValidateRange(0,2147483646)][int]$InTick,
    [Parameter(Mandatory)][ValidateRange(1,2147483647)][int]$OutTick,
    [Parameter(Mandatory)][string]$Output,
    [Parameter(Mandatory)][string]$Cache,
    [Parameter(Mandatory)][string]$Blender,
    [Parameter(Mandatory)][string]$Vrf,
    [ValidateRange(1,1000)][int]$Fps = 64,
    [ValidateRange(1,65535)][int]$Port = 29010,
    [ValidateRange(15,7200)][int]$TimeoutSeconds = 900,
    [string]$Cs2Dir = '',
    [string]$Map = '',
    [string]$MapDataTool = '',
    [string]$NativeHostOverride = '',
    [string]$RuntimeBinOverride = '',
    [string]$FxAssetsGameDir = '',
    [ValidateRange(320,16384)][int]$Width = 854,
    [ValidateRange(240,16384)][int]$Height = 480,
    [double]$PaddingMetres = 8,
    [Nullable[double]]$ViewDistanceMetres,
    [switch]$FullMap,
    [switch]$KeepMapFragments,
    [switch]$PackTextures,
    [switch]$BakedLighting = $true,
    [switch]$ReflectionProbes = $true,
    [switch]$NativeOverlay = $true,
    [switch]$LosslessPlates,
    [switch]$UseRunningGame
)

$ErrorActionPreference = 'Stop'
if ($InTick -ge $OutTick) { throw 'OutTick must be later than InTick.' }
if ([double]::IsNaN($PaddingMetres) -or [double]::IsInfinity($PaddingMetres) -or $PaddingMetres -lt 0 -or
    ($null -ne $ViewDistanceMetres -and ([double]::IsNaN($ViewDistanceMetres) -or
        [double]::IsInfinity($ViewDistanceMetres) -or $ViewDistanceMetres -le 0))) {
    throw 'Crop padding must be finite and nonnegative. A manual view distance must be finite and positive.'
}

$automation = Split-Path -Parent $PSScriptRoot
$blenderExe = (Get-Item -LiteralPath $Blender).FullName
$converter = (Get-Item -LiteralPath $Vrf).FullName
$demoFile = (Get-Item -LiteralPath $Demo).FullName
$netcon = Join-Path $automation 'netcon\cs2-netcon.ps1'
$outputFile = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output)
$cacheFolder = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Cache)
if ([IO.Path]::GetExtension($outputFile) -ne '.blend' -or (Test-Path -LiteralPath $outputFile)) {
    throw 'Output must be a new .blend file.'
}
if (-not $Cs2Dir) { $Cs2Dir = & (Join-Path $automation 'lib\Resolve-Cs2Dir.ps1') }
if (-not $Cs2Dir) { throw 'Counter-Strike 2 was not found.' }
$gameInfo = Join-Path $Cs2Dir 'game\csgo\gameinfo.gi'
if (-not (Test-Path -LiteralPath $gameInfo -PathType Leaf)) { throw 'The installed CS2 gameinfo.gi was not found.' }
$mapOverride = if ($Map) { (Get-Item -LiteralPath $Map).FullName } else { '' }
if (-not $MapDataTool) {
    $localMapTool = Join-Path (Split-Path -Parent $automation) 'build\x64-source2-release\AfxHookSource2\Release\MapDataTool.exe'
    if (Test-Path -LiteralPath $localMapTool -PathType Leaf) { $MapDataTool = $localMapTool }
}
$captureFormat = if ($LosslessPlates) { 'avi' } else { 'mp4' }

function Send-Cs2([string[]]$Commands) {
    & $netcon -Port $Port -Commands $Commands 6>&1 | Out-String -Width 4096
}

function Quote-ConsolePath([string]$Value) {
    if ($Value -match '[";\r\n]') { throw 'The capture folder contains an unsupported console character.' }
    '"' + $Value.Replace('\', '/') + '"'
}

function Close-ExportReplay {
    if ($UseRunningGame -or $recording) { return }
    $processFile = Join-Path $takeRoot 'session\launch\process-id.txt'
    if (-not (Test-Path -LiteralPath $processFile)) { return }
    $processId = 0
    if (-not [int]::TryParse((Get-Content -LiteralPath $processFile -Raw).Trim(), [ref]$processId)) { return }
    $process = Get-Process -Id $processId -ErrorAction SilentlyContinue
    if ($process -and $process.ProcessName -eq 'cs2' -and $process.StartTime -ge $launchStarted) {
        if (-not $process.CloseMainWindow()) {
            Write-Warning "Could not close the offline replay window (process $processId)."
        }
    }
}

$takeRoot = Join-Path ([IO.Path]::GetDirectoryName($outputFile)) ([IO.Path]::GetFileNameWithoutExtension($outputFile) + '-capture')
if (Test-Path -LiteralPath $takeRoot) { throw "The capture folder already exists at $takeRoot." }
$consoleTakeRoot = Quote-ConsolePath $takeRoot
New-Item -ItemType Directory -Path $takeRoot | Out-Null
$recording = $false
$launchStarted = Get-Date

try {
    if ($UseRunningGame) {
        $state = Send-Cs2 @('mirv_filmmaker demoprobe')
        $match = [regex]::Match($state, "(?m)^\[demoprobe\] RESOLVED = '(.+)'")
        if ($state -notmatch 'IsPlayingDemo=1' -or -not $match.Success -or
            [IO.Path]::GetFullPath($match.Groups[1].Value) -ine $demoFile) {
            throw 'The running CS2 session did not report the requested demo.'
        }
    } else {
        & (Join-Path $automation 'launch\launch-demo.ps1') -Demo $demoFile -Cs2Dir $Cs2Dir -Port $Port `
            -Width $Width -Height $Height -OutDir (Join-Path $takeRoot 'session') -RejectRunningGame -FreeMouse `
            -NativeHostOverride $NativeHostOverride -RuntimeBinOverride $RuntimeBinOverride -FxAssetsGameDir $FxAssetsGameDir
        if ($LASTEXITCODE) { throw "The CS2 demo launcher exited with code $LASTEXITCODE." }
    }

    $status = Send-Cs2 @('mirv_filmmaker render status')
    if ($status -notmatch 'job active\s*:\s*no') { throw "The render workspace is unavailable or busy.`n$status" }
    $oldSceneData = (Send-Cs2 @('mirv_filmmaker render scenedata'))
    if ($oldSceneData -notmatch 'scenedata=([01])') { throw 'The running SourceMVM build lacks Blender scene capture.' }
    $previousSceneData = $Matches[1]

    $null = Send-Cs2 @("mirv_filmmaker cosmetics spectate $SteamId", 'mirv_filmmaker editor on',
        'mirv_filmmaker render open')
    $null = Send-Cs2 @("mirv_filmmaker render output path $consoleTakeRoot", 'mirv_filmmaker render output project Blender',
        "mirv_filmmaker render output format $captureFormat", "mirv_filmmaker render output fps $Fps", 'mirv_filmmaker render pass hud none',
        'mirv_filmmaker render pass preset beauty', 'mirv_filmmaker render camera pov',
        "mirv_filmmaker render range custom $InTick $OutTick")
    if ($NativeOverlay) {
        $null = Send-Cs2 @('mirv_filmmaker render pass add matte gun', 'mirv_filmmaker render pass add beauty nofx')
        $passList = Send-Cs2 @('mirv_filmmaker render pass')
        if ($passList -notmatch '\bmatte_gun\b' -or $passList -notmatch '\bbeauty_nofx\b') {
            throw "The running SourceMVM build did not enable both native overlay passes.`n$passList"
        }
    }
    $armed = Send-Cs2 @('mirv_filmmaker render scenedata 1')
    if ($armed -notmatch 'scenedata=1') { throw "SourceMVM did not arm scene capture.`n$armed" }
    $reply = Send-Cs2 @('mirv_filmmaker render start')
    $recording = $true
    $done = $null
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    do {
        Start-Sleep -Seconds 1
        $take = Get-ChildItem -LiteralPath $takeRoot -Directory -Filter 'Blender_*' | Select-Object -First 1
        if ($take) {
            $metadata = Join-Path $take.FullName 'manifest.json'
            if (Test-Path -LiteralPath $metadata) {
                try { $done = Get-Content -LiteralPath $metadata -Raw | ConvertFrom-Json } catch { $done = $null }
            }
        } elseif ((Send-Cs2 @('mirv_filmmaker render status')) -match 'job active\s*:\s*no') {
            $recording = $false
            throw "SourceMVM did not start the capture.`n$reply"
        }
    } while ((-not $done -or $done.status -eq 'rendering') -and (Get-Date) -lt $deadline)

    if (-not $done -or $done.status -eq 'rendering') { throw "The capture is still running in $takeRoot." }
    $recording = $false
    if ($done.status -ne 'completed') { throw "SourceMVM capture ended with status $($done.status). See $metadata." }
    if ($done.startTick -ne $InTick -or $done.endTickExclusive -ne $OutTick -or $done.outputFps -ne $Fps -or
        $done.cameraSource -ne 'pov' -or $done.sceneData -ne 'scene.jsonl') {
        throw "SourceMVM completed a take with settings different from the request. See $metadata."
    }
    if ($NativeOverlay -and -not ($done.streams | Where-Object { $_.type -eq 'beauty' -and $_.elements -eq 'nofx' })) {
        throw "The recorder did not produce the requested effects comparison plate. See $metadata."
    }
    $frameIndex = 0
    $readHeader = $false
    foreach ($line in [IO.File]::ReadLines((Join-Path $take.FullName $done.sceneData))) {
        if (-not $readHeader) { $readHeader = $true; continue }
        $identity = [regex]::Match($line, '^\{"frame":([0-9]+),"tick":([0-9]+),"viewedSteamId":"([0-9]+)"')
        if (-not $identity.Success -or [int]$identity.Groups[1].Value -ne $frameIndex -or
            $identity.Groups[3].Value -ne $SteamId) {
            throw "The recorded POV could not be verified at frame $frameIndex. See $metadata."
        }
        if ($Fps -eq $done.demoTickRate -and [int]$identity.Groups[2].Value -ne ($InTick + $frameIndex)) {
            throw "The recorder skipped or repeated a demo tick at frame $frameIndex. See $metadata."
        }
        $frameIndex++
    }
    if ($frameIndex -ne $done.framesWritten -or ($Fps -eq $done.demoTickRate -and $frameIndex -ne ($OutTick - $InTick))) {
        throw "The recorded scene is missing frames for the requested range. See $metadata."
    }

    if (-not $UseRunningGame) { Close-ExportReplay }
    $runtime = if ($RuntimeBinOverride) { $RuntimeBinOverride } else {
        Join-Path (Split-Path -Parent $automation) 'build\source2-release\bin'
    }
    $smokeReader = Join-Path $runtime 'x64\FilmmakerDemoInfo\BlenderSmokeDemo.exe'
    if (Test-Path -LiteralPath $smokeReader -PathType Leaf) {
        $smokeFile = Join-Path $take.FullName 'smoke-journal.json'
        $journal = & $smokeReader $demoFile $InTick $OutTick
        if ($LASTEXITCODE -eq 0 -and $journal) {
            [IO.File]::WriteAllText($smokeFile, ($journal -join "`n"), [Text.UTF8Encoding]::new($false))
        } else {
            Write-Warning 'The demo smoke journal could not be read. The captured effects layer remains available.'
        }
    }
    $script = Join-Path $automation 'tools\blender_take.py'
    $numbers = [Globalization.CultureInfo]::InvariantCulture
    $importOptions = @('--take', $take.FullName, '--output', $outputFile, '--gameinfo', $gameInfo,
        '--vrf', $converter, '--cache', $cacheFolder, '--padding', $PaddingMetres.ToString($numbers))
    if ($null -ne $ViewDistanceMetres) { $importOptions += @('--view-distance', $ViewDistanceMetres.ToString($numbers)) }
    if ($FullMap) { $importOptions += '--full-map' }
    if ($KeepMapFragments) { $importOptions += '--keep-map-fragments' }
    if ($PackTextures) { $importOptions += '--pack-textures' }
    if ($mapOverride) { $importOptions += @('--map', $mapOverride) }
    if ($MapDataTool) {
        $importOptions += @('--map-data-tool', (Get-Item -LiteralPath $MapDataTool).FullName)
        if ($BakedLighting) { $importOptions += '--baked-lighting' }
    }
    if ($NativeOverlay) { $importOptions += '--native-overlay' }
    if (-not $ReflectionProbes) { $importOptions += '--no-reflection-probes' }
    & $blenderExe -b --factory-startup -Y --python-exit-code 1 --python $script -- @importOptions
    if ($LASTEXITCODE -or -not (Test-Path -LiteralPath $outputFile)) { throw "Blender failed to import $($take.FullName)." }
    $benchmark = Join-Path $automation 'tools\blender_take_benchmark.py'
    $report = [IO.Path]::ChangeExtension($outputFile, '.metrics.json')
    & $blenderExe -b --factory-startup -Y --python-exit-code 1 --python $benchmark -- --blend $outputFile --output $report
    if ($LASTEXITCODE) { throw "The scene was saved at $outputFile, but benchmarking failed." }
    Write-Output $outputFile
} finally {
    if ($UseRunningGame -and $null -ne $previousSceneData) {
        try { $null = Send-Cs2 @("mirv_filmmaker render scenedata $previousSceneData") } catch { Write-Warning $_.Exception.Message }
    }
    if (-not $UseRunningGame) { Close-ExportReplay }
}
