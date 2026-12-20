# Read the file-header protobuf without decoding every packet. These protocol
# boundaries match DemoRepair_ClassifyProtocol in the game browser.
function Read-DemoVarint([IO.BinaryReader]$Reader) {
    [long]$value = 0
    for ($shift = 0; $shift -lt 63; $shift += 7) {
        $byte = $Reader.ReadByte()
        $value = $value -bor ([long]($byte -band 127) -shl $shift)
        if ($byte -lt 128) { return $value }
    }
    throw 'Invalid demo header integer.'
}

function Get-DemoFileStamp([string]$File) {
    $item = Get-Item -LiteralPath $File -ErrorAction Stop
    return "$($item.Length):$($item.LastWriteTimeUtc.Ticks)"
}

function Get-DemoCacheKey([string]$File) {
    $full = [IO.Path]::GetFullPath($File).ToLowerInvariant()
    $sha = [Security.Cryptography.SHA256]::Create()
    try {
        $bytes = $sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($full))
        return ([BitConverter]::ToString($bytes).Replace('-', '').Substring(0, 16).ToLowerInvariant())
    } finally { $sha.Dispose() }
}

function Get-DemoProtocol([string]$File, [string]$Runtime = '') {
    $reader = [IO.BinaryReader]::new([IO.File]::OpenRead($File))
    try {
        $magic = [Text.Encoding]::ASCII.GetString($reader.ReadBytes(8)).TrimEnd([char]0)
        if ($magic -eq 'HL2DEMO') { throw 'Use the CS:GO port picker to select a CS2 map before recording this demo.' }
        if ($magic -ne 'PBDEMS2') { throw 'Expected a CS2 demo.' }
        $reader.BaseStream.Position = 16
        $cmd = Read-DemoVarint $reader
        if ($cmd -eq 65) {
            # Compressed DEM_FileHeader: delegate to FilmmakerDemoInfo -fast when available.
            if ($Runtime) {
                $infoExe = Join-Path $Runtime 'x64\FilmmakerDemoInfo\FilmmakerDemoInfo.exe'
                if (Test-Path -LiteralPath $infoExe -PathType Leaf) {
                    $meta = (& $infoExe $File '-fast' | ConvertFrom-Json)
                    if ($meta.networkProtocol -and $meta.networkProtocol -gt 0) { return [int]$meta.networkProtocol }
                }
            }
            throw 'Expected an uncompressed CS2 demo header.'
        }
        if ($cmd -ne 1) { throw 'Expected an uncompressed CS2 demo header.' }
        $null = Read-DemoVarint $reader
        $length = Read-DemoVarint $reader
        $end = $reader.BaseStream.Position + $length
        if ($length -gt 1048576 -or $end -gt $reader.BaseStream.Length) { throw 'Invalid CS2 header size.' }
        while ($reader.BaseStream.Position -lt $end) {
            $tag = Read-DemoVarint $reader
            if ($tag -eq 16) {
                $protocol = Read-DemoVarint $reader
                if ($reader.BaseStream.Position -gt $end -or $protocol -gt [int]::MaxValue -or $protocol -eq 0) {
                    throw 'Invalid CS2 network protocol.'
                }
                return $protocol
            }
            switch ($tag -band 7) {
                0 { $null = Read-DemoVarint $reader }
                1 { $reader.BaseStream.Position += 8 }
                2 { $size = Read-DemoVarint $reader; $reader.BaseStream.Position += $size }
                5 { $reader.BaseStream.Position += 4 }
                default { throw 'Unsupported CS2 demo header field.' }
            }
        }
        throw 'The demo has no network protocol.'
    } finally { $reader.Dispose() }
}

function Get-PlaybackAction([int]$Protocol) {
    if ($Protocol -lt 13948) { throw "Demo protocol $Protocol predates the available converter." }
    if ($Protocol -le 14141) { return 'upgrade' }
    if ($Protocol -lt 14172) { return 'check' }
    return 'play'
}

function Resolve-PlaybackDemo([string]$Source, [string]$Runtime, [string]$OutDir) {
    $protocol = Get-DemoProtocol $Source $Runtime
    $action = Get-PlaybackAction $protocol
    if ($action -eq 'play') { return $Source }
    $repair = Join-Path $Runtime 'x64\FilmmakerDemoRepair\FilmmakerDemoRepair.exe'
    $upgrade = Join-Path $Runtime 'x64\FilmmakerDemoUpgrade\cs2-demo-upgrade.exe'
    if (-not (Test-Path -LiteralPath $repair -PathType Leaf)) { throw 'Install FilmmakerDemoRepair with the CS2 runtime.' }

    # Content-aware persistent cache keyed by source path, size+mtime, and helper stamps
    # so repeated exports/launches reuse verified playback copies in <10 ms without duplicating 350 MB files.
    $srcStamp = Get-DemoFileStamp $Source
    $repStamp = Get-DemoFileStamp $repair
    $upgStamp = if ($action -eq 'upgrade' -and (Test-Path -LiteralPath $upgrade -PathType Leaf)) { Get-DemoFileStamp $upgrade } else { '' }
    $markerValue = "$srcStamp|$repStamp|$upgStamp"
    $cacheRoot = Join-Path $OutDir 'playback-cache'
    $folder = Join-Path $cacheRoot (Get-DemoCacheKey $Source)
    $fixed = Join-Path $folder 'playback.dem'
    $srcMarker = "$fixed.src"
    $cleanMarker = "$fixed.clean"

    if ((Test-Path -LiteralPath $fixed -PathType Leaf) -and (Test-Path -LiteralPath $srcMarker -PathType Leaf)) {
        if (([IO.File]::ReadAllText($srcMarker).Trim()) -eq $markerValue) {
            Write-Host "SourceMVM: reusing cached playback demo ($fixed)."
            return $fixed
        }
    }
    if ($action -ne 'upgrade' -and (Test-Path -LiteralPath $cleanMarker -PathType Leaf)) {
        if (([IO.File]::ReadAllText($cleanMarker).Trim()) -eq $markerValue) {
            Write-Host 'SourceMVM: demo verified clean (cached); no legacy decal repair needed.'
            return $Source
        }
    }

    $null = New-Item -ItemType Directory -Path $folder -Force
    $scan = $Source
    if ($action -eq 'upgrade') {
        if (-not (Test-Path -LiteralPath $upgrade -PathType Leaf)) { throw 'Install the CS2 demo upgrade helper with the runtime.' }
        Write-Host "SourceMVM: converting legacy demo protocol $protocol for offline playback..."
        $scan = Join-Path $folder 'upgraded.dem'
        & $upgrade $Source --output $scan --json > (Join-Path $folder 'upgrade.log')
        if ($LASTEXITCODE -or !(Test-Path -LiteralPath $scan) -or (Get-DemoProtocol $scan $Runtime) -le 14141) {
            throw "Legacy demo conversion failed. See $folder\upgrade.log"
        }
    }
    Write-Host 'SourceMVM: checking the demo for legacy decals...'
    $result = & $repair -in $scan -out $fixed
    if ($LASTEXITCODE -or -not $result) { throw "Demo repair failed. $result" }
    $details = $result | ConvertFrom-Json
    if (-not $details.ok) { throw "Demo repair failed. $($details.error)" }
    if (-not $details.neededRepair) {
        if ($action -eq 'upgrade') {
            Move-Item -LiteralPath $scan -Destination $fixed -Force
            [IO.File]::WriteAllText($srcMarker, $markerValue)
            Write-Host 'SourceMVM: legacy demo upgraded and cached (no legacy decal repair needed).'
            return $fixed
        }
        [IO.File]::WriteAllText($cleanMarker, $markerValue)
        Write-Host 'SourceMVM: demo checked. No legacy decal repair needed.'
        return $Source
    }
    if (!(Test-Path -LiteralPath $fixed) -or (Get-DemoProtocol $fixed $Runtime) -le 14141) { throw 'The repaired demo is unavailable.' }
    if ($action -eq 'upgrade' -and (Test-Path -LiteralPath $scan -PathType Leaf)) { Remove-Item -LiteralPath $scan -Force -ErrorAction SilentlyContinue }
    [IO.File]::WriteAllText($srcMarker, $markerValue)
    Write-Host "SourceMVM: removed $($details.messagesFound) legacy decal messages in $($details.framesTouched) packets from the playback copy."
    return $fixed
}

function Resolve-DemoFile {
    param([string]$InputPath, [string]$Cs2Dir, [string]$RepositoryRoot)

    $csgoDirectory = Join-Path $Cs2Dir 'game\csgo'
    $replayDirectory = Join-Path $csgoDirectory 'replays'

    if ([string]::IsNullOrWhiteSpace($InputPath)) {
        $newest = Get-ChildItem -LiteralPath $replayDirectory -Filter '*.dem' -File -ErrorAction SilentlyContinue |
            Sort-Object LastWriteTimeUtc -Descending |
            Select-Object -First 1
        if (-not $newest) {
            throw "No demos found under '$replayDirectory'. Pass -Demo with a .dem path."
        }
        return $newest.FullName
    }

    $candidates = New-Object System.Collections.Generic.List[string]
    [void]$candidates.Add($InputPath)
    if (-not [System.IO.Path]::IsPathRooted($InputPath)) {
        [void]$candidates.Add((Join-Path $repositoryRoot $InputPath))
        [void]$candidates.Add((Join-Path $csgoDirectory $InputPath))
        $replayRelative = $InputPath -replace '^[Rr]eplays[\\/]', ''
        [void]$candidates.Add((Join-Path $replayDirectory $replayRelative))
    }

    foreach ($candidate in $candidates) {
        $withExtension = if ([System.IO.Path]::GetExtension($candidate) -ieq '.dem') {
            $candidate
        } else {
            "$candidate.dem"
        }
        if (Test-Path -LiteralPath $withExtension -PathType Leaf) {
            return (Resolve-Path -LiteralPath $withExtension).Path
        }
    }

    throw "Demo '$InputPath' was not found. Checked the supplied path, the repository, game\csgo, and game\csgo\replays."
}

function Get-PlaydemoArgument {
    param([string]$DemoFile, [string]$Cs2Dir)

    $csgoDirectory = [System.IO.Path]::GetFullPath((Join-Path $Cs2Dir 'game\csgo')).TrimEnd('\', '/')
    $fullDemo = [System.IO.Path]::GetFullPath($DemoFile)
    $prefix = $csgoDirectory + [System.IO.Path]::DirectorySeparatorChar
    if ($fullDemo.StartsWith($prefix, [System.StringComparison]::OrdinalIgnoreCase)) {
        $argument = $fullDemo.Substring($prefix.Length)
    } else {
        $argument = $fullDemo
    }
    if ($argument.EndsWith('.dem', [System.StringComparison]::OrdinalIgnoreCase)) {
        $argument = $argument.Substring(0, $argument.Length - 4)
    }
    return ($argument -replace '\\', '/')
}
