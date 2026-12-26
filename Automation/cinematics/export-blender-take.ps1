[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Demo,
    [Parameter(Mandatory)][ValidatePattern('^(?:[0-9]{17}|0)$')][string]$SteamId,
    [Parameter(Mandatory)][ValidateRange(0,2147483646)][int]$InTick,
    [Parameter(Mandatory)][ValidateRange(1,2147483647)][int]$OutTick,
    [Parameter(Mandatory)][string]$Output,
    [Parameter(Mandatory)][string]$Cache,
    [Parameter(Mandatory)][string]$Blender,
    [Parameter(Mandatory)][string]$Vrf,
    [ValidateRange(1,1000)][int]$Fps = 64,
    [ValidateRange(0,640)][int]$LeadInTicks = 0,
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
    [ValidateSet('cycles','eevee')][string]$Engine = 'cycles',
    [ValidateRange(0,8192)][int]$MaxTexture = 2048,
    [double[]]$AreaCenter,
    # Windows PowerShell -File cannot bind a comma-delimited string to double[].
    # Prefix avoids interpreting a negative X coordinate as a switch.
    [string]$AreaCenterCsv = '',
    [string]$CancelFile = '',
    [ValidateSet('default','authored','basic')][string]$LightingMode = 'default',
    [ValidateSet('currentViewer','pov','thirdPerson','freeCamera','cameraPath','followCamera')]
    [string]$WorkspaceCamera = 'pov',
    [switch]$NativeCapture,
    [Nullable[double]]$AreaRadiusMetres,
    [double]$PaddingMetres = 8,
    [Nullable[double]]$ViewDistanceMetres,
    [switch]$FullMap,
    [switch]$VisibleArea,
    [switch]$KeepMapFragments,
    [switch]$PackTextures,
    [switch]$BakedLighting = $true,
    [switch]$ReflectionProbes = $true,
    [switch]$MapCables = $true,
    [switch]$MapSounds,
    [switch]$NativeOverlay = $true,
    [switch]$LosslessPlates,
    [switch]$ResumeCapture,
    [switch]$UseRunningGame
)

$ErrorActionPreference = 'Stop'
if ($NativeCapture -and ($ResumeCapture -or $UseRunningGame)) {
    throw 'NativeCapture imports only the completed recording from this workspace.'
}
if (-not $NativeCapture -and $WorkspaceCamera -ne 'pov') {
    throw 'A custom workspace camera requires a native recording.'
}
if ($SteamId -eq '0' -and $WorkspaceCamera -eq 'pov') { throw 'A POV export requires a spectated player.' }
if ($NativeCapture -and ($WorkspaceCamera -ne 'pov') -and $SteamId -ne '0') {
    throw 'Pass a player only for a POV recording.'
}
if ($LightingMode -ne 'default') { $BakedLighting = $false }
if ($LightingMode -eq 'basic') { $MapDataTool = '' }
if ($PSBoundParameters.ContainsKey('AreaCenterCsv')) {
    if ($PSBoundParameters.ContainsKey('AreaCenter') -or $AreaCenterCsv -notmatch '^xyz:') {
        throw 'Specify area coordinates only once, as three numbers.'
    }
    $parts = $AreaCenterCsv.Substring(4).Split(',')
    if ($parts.Count -ne 3) { throw 'AreaCenterCsv requires X,Y,Z.' }
    $AreaCenter = @(foreach ($part in $parts) {
        [double]::Parse($part, [Globalization.NumberStyles]::Float, [Globalization.CultureInfo]::InvariantCulture)
    })
}
$explicitArea = $PSBoundParameters.ContainsKey('AreaCenter') -or $PSBoundParameters.ContainsKey('AreaCenterCsv') -or
    $PSBoundParameters.ContainsKey('AreaRadiusMetres')
if ($explicitArea) {
    if ($null -eq $AreaCenter -or $AreaCenter.Count -ne 3 -or $null -eq $AreaRadiusMetres -or
        [double]::IsNaN($AreaRadiusMetres) -or $AreaRadiusMetres -lt 4 -or $AreaRadiusMetres -gt 150) {
        throw 'An area needs three finite coordinates and a radius of 4 to 150 metres.'
    }
    foreach ($component in $AreaCenter) {
        if ([double]::IsNaN($component) -or [math]::Abs($component) -gt 1000000) {
            throw 'A selected area coordinate is invalid or outside the supported range.'
        }
    }
    if ($FullMap -or $VisibleArea -or $null -ne $ViewDistanceMetres) {
        throw 'Select the explicit area, camera crop, or full map, not a combination.'
    }
}
if ($FullMap -and ($VisibleArea -or $null -ne $ViewDistanceMetres)) {
    throw 'FullMap cannot be combined with a camera crop.'
}
# Optional extra captured frames let the recorder settle before the requested edit.
$captureStart = $InTick - $LeadInTicks
if ($captureStart -lt 64) { throw 'The first capture tick must leave 64 ticks for the pre-roll seek.' }
if ($InTick -ge $OutTick) { throw 'OutTick must be later than InTick.' }
if ([double]::IsNaN($PaddingMetres) -or [double]::IsInfinity($PaddingMetres) -or $PaddingMetres -lt 0 -or
    ($null -ne $ViewDistanceMetres -and ([double]::IsNaN($ViewDistanceMetres) -or
        [double]::IsInfinity($ViewDistanceMetres) -or $ViewDistanceMetres -le 0))) {
    throw 'Crop padding must be finite and nonnegative. A manual view distance must be finite and positive.'
}

$automation = Split-Path -Parent $PSScriptRoot
$blenderExe = (Get-Item -LiteralPath $Blender).FullName
# Check before recording: an older Blender only fails once CS2 has already captured the take.
$blenderVersion = [regex]::Match((& $blenderExe --version | Out-String), '(?m)^Blender (\d+)\.\d+(\.\d+)?')
if (-not $blenderVersion.Success) { throw "Could not read the Blender version from $blenderExe." }
if ([int]$blenderVersion.Groups[1].Value -lt 5) {
    throw "Blender export needs Blender 5.0 or newer, but $blenderExe is $($blenderVersion.Value)."
}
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
if ($LightingMode -ne 'basic' -and -not $MapDataTool -and (-not $mapOverride -or [IO.Path]::GetExtension($mapOverride) -eq '.vpk')) {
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

function Test-ExportCanceled {
    if ($CancelFile) { return Test-Path -LiteralPath $CancelFile -PathType Leaf }
    return $env:SOURCEMVM_EXPORT_CANCEL -and (Test-Path -LiteralPath $env:SOURCEMVM_EXPORT_CANCEL)
}

# A folder listing can report a stale size for a file the game still has open, so ask the file itself.
function Get-OpenFileLength([string]$Path) {
    try {
        $file = [IO.File]::Open($Path, 'Open', 'Read', 'ReadWrite, Delete')
        try { $file.Length } finally { $file.Dispose() }
    } catch { 0 }
}

function Close-ExportReplay {
    if ($NativeCapture -or $UseRunningGame -or $ResumeCapture -or $recording) { return }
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
$consoleTakeRoot = Quote-ConsolePath $takeRoot
$source = Get-Item -LiteralPath $demoFile
$identityFile = Join-Path $takeRoot 'source.json'
if ($ResumeCapture -or $NativeCapture) {
    if ($UseRunningGame) { throw 'ResumeCapture uses only the saved recording.' }
    if ($ResumeCapture) {
        $stamp = Get-Content -Raw -LiteralPath $identityFile | ConvertFrom-Json
        if ($stamp.path -ine $demoFile -or $stamp.bytes -ne $source.Length -or
            $stamp.modified -ne $source.LastWriteTimeUtc.Ticks.ToString()) {
            throw 'This capture belongs to a different demo or the demo has changed. Choose a new output name.'
        }
    }
    $takes = @(Get-ChildItem -LiteralPath $takeRoot -Directory -Filter 'Blender_*')
    if ($takes.Count -ne 1) { throw 'Expected exactly one completed recording for this output.' }
    $take = $takes[0]
    $metadata = Join-Path $take.FullName 'manifest.json'
    # The recorder writes UTF-8 without a BOM, which Windows PowerShell would read as ANSI.
    $done = Get-Content -LiteralPath $metadata -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($NativeCapture) {
        if (-not $done.demo -or [IO.Path]::GetFullPath($done.demo) -ine $demoFile -or
            $done.width -ne $Width -or $done.height -ne $Height -or $done.status -ne 'completed') {
            throw 'The native recording does not match this demo and resolution.'
        }
        if (-not (Test-Path -LiteralPath $identityFile)) {
            @{ path = $demoFile; bytes = $source.Length; modified = $source.LastWriteTimeUtc.Ticks.ToString() } |
                ConvertTo-Json | Set-Content -Encoding UTF8 -LiteralPath $identityFile
        }
    }
    Write-Output 'SourceMVM: validating the existing recording...'
    if (Test-ExportCanceled) { throw 'Export canceled before validating the recording.' }
} else {
    if (Test-Path -LiteralPath $takeRoot) { throw "The capture folder already exists at $takeRoot. Choose a new name or resume its completed recording." }
    New-Item -ItemType Directory -Path $takeRoot | Out-Null
    @{ path = $demoFile; bytes = $source.Length; modified = $source.LastWriteTimeUtc.Ticks.ToString() } |
        ConvertTo-Json | Set-Content -Encoding UTF8 -LiteralPath $identityFile
}
$recording = $false
$launchStarted = Get-Date

try {
    if (-not $ResumeCapture -and -not $NativeCapture) {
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
        $supportsPov = $oldSceneData -match 'pov=([0-9]+)'
        if ($supportsPov -and $Matches[1] -ne '0') { $previousSceneData += " $($Matches[1])" }

        if (-not $supportsPov) { $null = Send-Cs2 @("mirv_filmmaker cosmetics spectate $SteamId") }
        $null = Send-Cs2 @('mirv_filmmaker editor on',
            'mirv_filmmaker render open')
        $null = Send-Cs2 @("mirv_filmmaker render output path $consoleTakeRoot", 'mirv_filmmaker render output project Blender',
            "mirv_filmmaker render output format $captureFormat", "mirv_filmmaker render output fps $Fps", 'mirv_filmmaker render pass hud none',
            'mirv_filmmaker render pass killfeed 0', 'mirv_filmmaker render pass clear',
            'mirv_filmmaker render pass add beauty all', 'mirv_filmmaker render camera pov',
            "mirv_filmmaker render range custom $captureStart $OutTick")
        if ($NativeOverlay) {
            $null = Send-Cs2 @('mirv_filmmaker render pass add matte gun', 'mirv_filmmaker render pass add beauty nofx')
        }
        $passList = Send-Cs2 @('mirv_filmmaker render pass')
        if ($passList -notmatch '(?m)^\s*beauty\s+' -or
            ($NativeOverlay -and ($passList -notmatch '\bmatte_gun\b' -or $passList -notmatch '\bbeauty_nofx\b'))) {
            throw "The running SourceMVM build did not enable all requested Blender passes.`n$passList"
        }
        $armCommand = 'mirv_filmmaker render scenedata 1'
        if ($supportsPov) { $armCommand += " $SteamId" }
        $armed = Send-Cs2 @($armCommand)
        if ($supportsPov -and $armed -notmatch "pov=$SteamId") { throw "The requested POV was not armed. $armed" }
        if ($armed -notmatch 'scenedata=1') { throw "SourceMVM did not arm scene capture.`n$armed" }
        if (Test-ExportCanceled) { throw 'Export canceled before recording.' }
        Write-Output "SourceMVM: recording ticks $InTick to $OutTick (exclusive)."
        $reply = Send-Cs2 @('mirv_filmmaker render start')
        $recording = $true
        $done = $null
        $cancelRequested = $false
        $recordedBytes = 0
        $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
        do {
            Start-Sleep -Seconds 1
            if (-not $cancelRequested -and (Test-ExportCanceled)) {
                $null = Send-Cs2 @('mirv_filmmaker render cancel')
                $cancelRequested = $true
            }
            $take = Get-ChildItem -LiteralPath $takeRoot -Directory -Filter 'Blender_*' | Select-Object -First 1
            if ($take) {
                $metadata = Join-Path $take.FullName 'manifest.json'
                if (Test-Path -LiteralPath $metadata) {
                    try { $done = Get-Content -LiteralPath $metadata -Raw -Encoding UTF8 | ConvertFrom-Json } catch { $done = $null }
                }
                # The limit is time without progress, so a long clip that is still recording keeps going.
                $size = Get-OpenFileLength (Join-Path $take.FullName 'scene.jsonl')
                if ($size -gt $recordedBytes) {
                    $recordedBytes = $size
                    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
                }
            } elseif ((Send-Cs2 @('mirv_filmmaker render status')) -match 'job active\s*:\s*no') {
                $recording = $false
                throw "SourceMVM did not start the capture.`n$reply"
            }
        } while ((-not $done -or $done.status -eq 'rendering') -and (Get-Date) -lt $deadline)

        if (-not $done -or $done.status -eq 'rendering') {
            $null = Send-Cs2 @('mirv_filmmaker render cancel')
            throw "The recording made no progress for $TimeoutSeconds seconds. Requested a safe stop. Check $takeRoot for partial frames."
        }
    }
    $recording = $false
    if ($done.status -ne 'completed') { throw "SourceMVM capture ended with status $($done.status). $($done.notes) See $metadata." }
    if ($done.startTick -ne $captureStart -or $done.endTickExclusive -ne $OutTick -or $done.outputFps -ne $Fps -or
        $done.cameraSource -ne $WorkspaceCamera -or $done.sceneData -ne 'scene.jsonl') {
        throw "SourceMVM completed a take with settings different from the request. See $metadata."
    }
    if ($NativeOverlay -and -not ($done.streams | Where-Object { $_.type -eq 'beauty' -and $_.elements -eq 'nofx' })) {
        throw "The recorder did not produce the requested effects comparison plate. See $metadata."
    }
    $frameIndex = 0
    $selectedFrames = 0
    $readHeader = $false
    foreach ($line in [IO.File]::ReadLines((Join-Path $take.FullName $done.sceneData))) {
        if (-not $readHeader) { $readHeader = $true; continue }
        # A frame has no viewedSteamId while the camera watches a bot or nobody. Only a POV take needs one.
        $identity = [regex]::Match($line, '^\{"frame":([0-9]+),"tick":([0-9]+)(?:,"viewedSteamId":"([0-9]+)")?')
        if (-not $identity.Success -or [int]$identity.Groups[1].Value -ne $frameIndex -or
            ($WorkspaceCamera -eq 'pov' -and $identity.Groups[3].Value -ne $SteamId)) {
            throw "The recorded POV could not be verified at frame $frameIndex. See $metadata."
        }
        $recordedTick = [int]$identity.Groups[2].Value
        if ($recordedTick -ge $InTick -and $recordedTick -lt $OutTick) {
            if ($Fps -eq $done.demoTickRate -and $recordedTick -ne ($InTick + $selectedFrames)) {
                throw "Expected tick $($InTick + $selectedFrames) but recorded $recordedTick at frame $frameIndex. See $metadata."
            }
            $selectedFrames++
        }
        $frameIndex++
        if (($frameIndex % 64) -eq 0 -and (Test-ExportCanceled)) { throw 'Export canceled during validation.' }
    }
    if ($selectedFrames -eq 0 -or $frameIndex -ne $done.framesWritten -or ($Fps -eq $done.demoTickRate -and $selectedFrames -ne ($OutTick - $InTick))) {
        throw "The recorded scene is missing frames for the requested range. See $metadata."
    }

    if (-not $UseRunningGame -and -not $NativeCapture) { Close-ExportReplay }
    $runtime = if ($RuntimeBinOverride) { $RuntimeBinOverride } else {
        Join-Path (Split-Path -Parent $automation) 'build\source2-release\bin'
    }
    $smokeReader = Join-Path $runtime 'x64\FilmmakerDemoInfo\BlenderSmokeDemo.exe'
    if (Test-Path -LiteralPath $smokeReader -PathType Leaf) {
        $smokeFile = Join-Path $take.FullName 'smoke-journal.json'
        Write-Output 'SourceMVM: reading smoke and fire changes from the original demo...'
        $journal = & $smokeReader $demoFile $InTick $OutTick
        if ($LASTEXITCODE -eq 0 -and $journal) {
            [IO.File]::WriteAllText($smokeFile, ($journal -join "`n"), [Text.UTF8Encoding]::new($false))
        } else {
            Write-Warning 'The demo smoke journal could not be read. The captured effects layer remains available.'
        }
    } else {
        Write-Warning "Smoke, fire and breakable props are missing from this scene: $smokeReader was not found. Reinstall the CS2 runtime to add them."
    }
    if (Test-ExportCanceled) { throw 'Export canceled before import.' }
    $script = Join-Path (Split-Path -Parent $automation) 'Python\blender\blender_take.py'
    $numbers = [Globalization.CultureInfo]::InvariantCulture
    $importOptions = @('--take', $take.FullName, '--output', $outputFile, '--gameinfo', $gameInfo,
        '--vrf', $converter, '--cache', $cacheFolder, '--padding', $PaddingMetres.ToString($numbers),
        '--engine', $Engine, '--max-texture', "$MaxTexture")
    $importOptions += @('--in-tick', "$InTick", '--out-tick', "$OutTick")
    if ($null -ne $ViewDistanceMetres) { $importOptions += @('--view-distance', $ViewDistanceMetres.ToString($numbers)) }
    if ($CancelFile) { $importOptions += @('--cancel-file', $CancelFile) }
    if ($explicitArea) {
        $importOptions += @('--area-center',
            $AreaCenter[0].ToString($numbers), $AreaCenter[1].ToString($numbers), $AreaCenter[2].ToString($numbers),
            '--area-radius', $AreaRadiusMetres.ToString($numbers))
    }
    if ($FullMap) { $importOptions += @('--full-map', '--texture-detail', '0') }
    if ($VisibleArea -and -not $FullMap) { $importOptions += '--visible-area' }
    if ($KeepMapFragments) { $importOptions += '--keep-map-fragments' }
    if ($PackTextures) { $importOptions += '--pack-textures' }
    if ($mapOverride) { $importOptions += @('--map', $mapOverride) }
    if ($MapDataTool) {
        $importOptions += @('--map-data-tool', (Get-Item -LiteralPath $MapDataTool).FullName)
        if ($BakedLighting) { $importOptions += '--baked-lighting' }
        if (-not $MapCables) { $importOptions += '--no-map-cables' }
        if ($MapSounds) { $importOptions += '--map-sounds' }
    }
    if ($NativeOverlay) { $importOptions += '--native-overlay' }
    if (-not $ReflectionProbes) { $importOptions += '--no-reflection-probes' }
    Write-Output 'SourceMVM: building the editable scene in background Blender...'
    & $blenderExe -b --factory-startup -Y --python-exit-code 1 --python $script -- @importOptions
    if ($LASTEXITCODE -or -not (Test-Path -LiteralPath $outputFile)) { throw "Blender failed to import $($take.FullName)." }
    if (Test-ExportCanceled) { Write-Output "SourceMVM: saved $outputFile; skipped playback check."; return }
    Write-Output 'SourceMVM: saved the project. Reopening it to check playback...'
    $benchmark = Join-Path (Split-Path -Parent $automation) 'Python\blender\blender_take_benchmark.py'
    $report = [IO.Path]::ChangeExtension($outputFile, '.metrics.json')
    & $blenderExe -b --factory-startup -Y --python-exit-code 1 --python $benchmark -- --blend $outputFile --output $report
    if ($LASTEXITCODE) { Write-Warning "The scene was saved at $outputFile, but benchmarking failed." }
    Write-Output $outputFile
} finally {
    if ($UseRunningGame -and $null -ne $previousSceneData) {
        try { $null = Send-Cs2 @("mirv_filmmaker render scenedata $previousSceneData") } catch { Write-Warning $_.Exception.Message }
    }
    if (-not $UseRunningGame -and -not $NativeCapture) { Close-ExportReplay }
}
